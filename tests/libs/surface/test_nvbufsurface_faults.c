/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract fault-injection tests for libnvbufsurface (nvbufsurface.c,
 * nvbufsurface_va.c, nvbufsurface_egl.c) using GNU ld --wrap hooks.
 */
#define _GNU_SOURCE
#define __HIP_PLATFORM_AMD__ 1
#define EGL_EGLEXT_PROTOTYPES

#include "nvbufsurface_priv.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <dirent.h>
#include <drm_fourcc.h>
#include <errno.h>
#include <fcntl.h>
#include <gbm.h>
#include <hip/hip_runtime_api.h>
#include <limits.h>
#include <linux/dma-buf.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <va/va.h>
#include <va/va_drm.h>
#include <va/va_drmcommon.h>
#include <xf86drm.h>

static int g_fail = 0;

#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

/* ---- Fault toggles ---- */
static int g_fail_calloc_at = 0;
static int g_fail_realloc_at = 0;
static int g_fail_opendir = 0;
static int g_fail_open_render = 0;
static int g_fail_dup = 0;
static int g_fstat_huge_size = 0;
static int g_fail_mmap = 0;
static int g_fail_munmap = 0;
static int g_ioctl_mode = 0; /* 0=real, 1=ok, 2=EIO on 1st, 3=ok 1st then EIO 2nd */
static int g_ioctl_calls = 0;

/* Simulated HIP state */
static int g_sim_hip = 1;
static int g_hip_cur_dev = 0;
static int g_hip_fail_get_dev_at = 0;
static int g_hip_fail_set_dev_at = 0;
static int g_hip_bad_busid = 0;
static int g_hip_fail_memcpy_at = 0;
static int g_hip_fail_sync = 0;
static int g_hip_fail_import = 0;
static int g_hip_fail_get_mapped = 0;
static int g_hip_fail_host_devptr = 0;

/* Simulated DRM/VA state */
static int g_sim_va = 1;
static int g_drm_fail_get_dev = 0;
static int g_va_fail_get_dpy = 0;
static int g_va_fail_init = 0;
static int g_va_fail_create_surf = 0;
static int g_va_fail_sync_surf = 0;
static int g_va_fail_export_at = 0; /* 1=fail 1st only, 2=fail both */
static int g_va_export_calls = 0;
static int g_va_export_neg_fd = 0;
static int g_va_export_single_plane = 0;
static int g_va_export_tiny_size = 0;

/* Internal VA seam hook overrides */
static int g_hook_va_desc_mode = 0;
/* 0=real, 1=fail, 2=wrong plane_count, 3=small pitch, 4=overflow total,
 * 5=single plane NV12 (for EGL synth_uv), 6=neg fd (for EGL push_plane fail) */
static int g_hook_hip_acquire_mode = 0; /* 0=real, 1=fail 1st, 2=ok with NULL, 3=fail 2nd */
static int g_hook_hip_acquire_calls = 0;
static int g_hook_map_cpu_mode = 0; /* 0=real, 1=fail, 2=ok with NULL */
static int g_hook_sync_cpu_fail = 0;
static int g_hook_sync_dev_fail = 0;
static int g_hook_backend_create_fail = 0;
static int g_hook_from_dmabuf_fail = 0;

/* Simulated GBM/EGL state */
static int g_sim_egl = 1;
static int g_egl_fail_gbm = 0;
static int g_egl_no_ext_platform = 0;
static int g_egl_fail_platform_dpy = 0;
static int g_egl_fail_init = 0;
static int g_egl_no_dmabuf_ext = 0;
static int g_egl_no_khr_image_procs = 0;
static int g_egl_no_core_image_procs = 0;
static int g_egl_fail_bind_api = 0;
static int g_egl_fail_choose_cfg = 0;
static int g_egl_fail_create_ctx = 0;
static int g_egl_fail_make_current = 0;
static int g_egl_create_img_fail_count = 0;

static int g_dummy_va_dpy = 1;
static int g_dummy_gbm = 1;
static int g_dummy_egl_dpy = 1;
static int g_dummy_egl_ctx = 1;
static int g_dummy_egl_img = 1;

static int make_memfd(size_t sz)
{
    int fd = memfd_create("nvbuf_fault", MFD_CLOEXEC);
    if (fd >= 0 && ftruncate(fd, (off_t)sz) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

/* ---- Wrappers ---- */
void *__real_calloc(size_t nmemb, size_t size);
void *__wrap_calloc(size_t nmemb, size_t size)
{
    if (g_fail_calloc_at > 0) {
        g_fail_calloc_at--;
        if (g_fail_calloc_at == 0)
            return NULL;
    }
    return __real_calloc(nmemb, size);
}

void *__real_realloc(void *ptr, size_t size);
void *__wrap_realloc(void *ptr, size_t size)
{
    if (g_fail_realloc_at > 0) {
        g_fail_realloc_at--;
        if (g_fail_realloc_at == 0)
            return NULL;
    }
    return __real_realloc(ptr, size);
}

static DIR *const kFakeDriDir = (DIR *)(uintptr_t)0xfeedface;
static int g_fake_dri_idx = 0;

DIR *__real_opendir(const char *name);
DIR *__wrap_opendir(const char *name)
{
    if (name && strcmp(name, "/dev/dri") == 0) {
        if (g_fail_opendir) {
            g_fail_opendir = 0;
            errno = ENOENT;
            return NULL;
        }
        if (g_sim_va) {
            g_fake_dri_idx = 0;
            return kFakeDriDir;
        }
    }
    return __real_opendir(name);
}

struct dirent *__real_readdir(DIR *d);
struct dirent *__wrap_readdir(DIR *d)
{
    if (d == kFakeDriDir) {
        static struct dirent ent;
        if (g_fake_dri_idx == 0) {
            g_fake_dri_idx++;
            memset(&ent, 0, sizeof(ent));
            snprintf(ent.d_name, sizeof(ent.d_name), "card0");
            return &ent;
        }
        if (g_fake_dri_idx == 1) {
            g_fake_dri_idx++;
            memset(&ent, 0, sizeof(ent));
            snprintf(ent.d_name, sizeof(ent.d_name), "renderD128");
            return &ent;
        }
        return NULL;
    }
    return __real_readdir(d);
}

int __real_closedir(DIR *d);
int __wrap_closedir(DIR *d)
{
    if (d == kFakeDriDir)
        return 0;
    return __real_closedir(d);
}

int __real_open(const char *path, int flags, ...);
int __wrap_open(const char *path, int flags, ...)
{
    mode_t mode = 0;
    if (flags & (O_CREAT | O_TMPFILE)) {
        va_list ap;
        va_start(ap, flags);
        mode = (mode_t)va_arg(ap, int);
        va_end(ap);
    }
    if (path && strncmp(path, "/dev/dri/renderD", 16) == 0) {
        if (g_fail_open_render > 0) {
            g_fail_open_render--;
            errno = EACCES;
            return -1;
        }
        if (g_sim_va)
            return make_memfd(4096);
    }
    if (path && strcmp(path, "/fake/drm0") == 0)
        return make_memfd(4096);
    if (flags & (O_CREAT | O_TMPFILE))
        return __real_open(path, flags, mode);
    return __real_open(path, flags);
}

int __real_dup(int fd);
int __wrap_dup(int fd)
{
    if (g_fail_dup > 0) {
        g_fail_dup--;
        errno = EMFILE;
        return -1;
    }
    return __real_dup(fd);
}

int __real_fstat(int fd, struct stat *st);
int __wrap_fstat(int fd, struct stat *st)
{
    int rc = __real_fstat(fd, st);
    if (rc == 0 && g_fstat_huge_size > 0) {
        g_fstat_huge_size--;
        st->st_size = (off_t)UINT32_MAX + 4096;
    }
    return rc;
}

void *__real_mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off);
void *__wrap_mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off)
{
    if (g_fail_mmap > 0) {
        g_fail_mmap--;
        errno = ENOMEM;
        return MAP_FAILED;
    }
    return __real_mmap(addr, len, prot, flags, fd, off);
}

int __real_munmap(void *addr, size_t len);
int __wrap_munmap(void *addr, size_t len)
{
    if (g_fail_munmap > 0) {
        g_fail_munmap--;
        errno = EINVAL;
        return -1;
    }
    return __real_munmap(addr, len);
}

int __real_ioctl(int fd, unsigned long req, ...);
int __wrap_ioctl(int fd, unsigned long req, ...)
{
    va_list ap;
    va_start(ap, req);
    void *arg = va_arg(ap, void *);
    va_end(ap);
    if (req == DMA_BUF_IOCTL_SYNC && g_ioctl_mode != 0) {
        g_ioctl_calls++;
        if (g_ioctl_mode == 1)
            return 0;
        if (g_ioctl_mode == 2) {
            errno = EIO;
            return -1;
        }
        if (g_ioctl_mode == 3) {
            if (g_ioctl_calls == 1)
                return 0;
            errno = EIO;
            return -1;
        }
    }
    return __real_ioctl(fd, req, arg);
}

/* ---- HIP wrappers ---- */
hipError_t __real_hipGetDevice(int *dev);
hipError_t __wrap_hipGetDevice(int *dev)
{
    if (g_hip_fail_get_dev_at > 0) {
        g_hip_fail_get_dev_at--;
        if (g_hip_fail_get_dev_at == 0)
            return hipErrorInvalidDevice;
    }
    if (g_sim_hip) {
        *dev = g_hip_cur_dev;
        return hipSuccess;
    }
    return __real_hipGetDevice(dev);
}

hipError_t __real_hipSetDevice(int dev);
hipError_t __wrap_hipSetDevice(int dev)
{
    if (g_hip_fail_set_dev_at > 0) {
        g_hip_fail_set_dev_at--;
        if (g_hip_fail_set_dev_at == 0)
            return hipErrorInvalidDevice;
    }
    if (g_sim_hip) {
        g_hip_cur_dev = dev;
        return hipSuccess;
    }
    return __real_hipSetDevice(dev);
}

hipError_t __real_hipDeviceGetPCIBusId(char *busid, int len, int dev);
hipError_t __wrap_hipDeviceGetPCIBusId(char *busid, int len, int dev)
{
    if (g_sim_hip) {
        if (g_hip_bad_busid) {
            snprintf(busid, (size_t)len, "invalid-busid");
            return hipSuccess;
        }
        snprintf(busid, (size_t)len, "0000:03:00.%d", dev & 7);
        return hipSuccess;
    }
    return __real_hipDeviceGetPCIBusId(busid, len, dev);
}

hipError_t __real_hipMalloc(void **ptr, size_t size);
hipError_t __wrap_hipMalloc(void **ptr, size_t size)
{
    if (g_sim_hip) {
        *ptr = malloc(size ? size : 1);
        return *ptr ? hipSuccess : hipErrorOutOfMemory;
    }
    return __real_hipMalloc(ptr, size);
}

hipError_t __real_hipMallocManaged(void **ptr, size_t size, unsigned int flags);
hipError_t __wrap_hipMallocManaged(void **ptr, size_t size, unsigned int flags)
{
    if (g_sim_hip) {
        (void)flags;
        *ptr = malloc(size ? size : 1);
        return *ptr ? hipSuccess : hipErrorOutOfMemory;
    }
    return __real_hipMallocManaged(ptr, size, flags);
}

hipError_t __real_hipFree(void *ptr);
hipError_t __wrap_hipFree(void *ptr)
{
    if (g_sim_hip) {
        free(ptr);
        return hipSuccess;
    }
    return __real_hipFree(ptr);
}

hipError_t __real_hipHostRegister(void *ptr, size_t size, unsigned int flags);
hipError_t __wrap_hipHostRegister(void *ptr, size_t size, unsigned int flags)
{
    if (g_sim_hip) {
        (void)ptr;
        (void)size;
        (void)flags;
        return hipSuccess;
    }
    return __real_hipHostRegister(ptr, size, flags);
}

hipError_t __real_hipHostUnregister(void *ptr);
hipError_t __wrap_hipHostUnregister(void *ptr)
{
    if (g_sim_hip) {
        (void)ptr;
        return hipSuccess;
    }
    return __real_hipHostUnregister(ptr);
}

hipError_t __real_hipHostGetDevicePointer(void **devPtr, void *hostPtr, unsigned int flags);
hipError_t __wrap_hipHostGetDevicePointer(void **devPtr, void *hostPtr, unsigned int flags)
{
    (void)flags;
    if (g_hip_fail_host_devptr > 0) {
        g_hip_fail_host_devptr--;
        return hipErrorInvalidValue;
    }
    if (g_sim_hip) {
        *devPtr = hostPtr;
        return hipSuccess;
    }
    return __real_hipHostGetDevicePointer(devPtr, hostPtr, flags);
}

hipError_t __real_hipMemcpy(void *dst, const void *src, size_t size, hipMemcpyKind kind);
hipError_t __wrap_hipMemcpy(void *dst, const void *src, size_t size, hipMemcpyKind kind)
{
    if (g_hip_fail_memcpy_at > 0) {
        g_hip_fail_memcpy_at--;
        if (g_hip_fail_memcpy_at == 0)
            return hipErrorInvalidValue;
    }
    if (g_sim_hip) {
        (void)kind;
        memcpy(dst, src, size);
        return hipSuccess;
    }
    return __real_hipMemcpy(dst, src, size, kind);
}

hipError_t __real_hipDeviceSynchronize(void);
hipError_t __wrap_hipDeviceSynchronize(void)
{
    if (g_hip_fail_sync > 0) {
        g_hip_fail_sync--;
        return hipErrorUnknown;
    }
    if (g_sim_hip)
        return hipSuccess;
    return __real_hipDeviceSynchronize();
}

hipError_t __real_hipImportExternalMemory(hipExternalMemory_t *ext,
                                          const hipExternalMemoryHandleDesc *desc);
hipError_t __wrap_hipImportExternalMemory(hipExternalMemory_t *ext,
                                          const hipExternalMemoryHandleDesc *desc)
{
    if (g_hip_fail_import > 0) {
        g_hip_fail_import--;
        return hipErrorInvalidValue;
    }
    if (g_sim_hip) {
        (void)desc;
        *ext = (hipExternalMemory_t)malloc(16);
        return *ext ? hipSuccess : hipErrorOutOfMemory;
    }
    return __real_hipImportExternalMemory(ext, desc);
}

hipError_t __real_hipExternalMemoryGetMappedBuffer(void **devPtr, hipExternalMemory_t ext,
                                                   const hipExternalMemoryBufferDesc *desc);
hipError_t __wrap_hipExternalMemoryGetMappedBuffer(void **devPtr, hipExternalMemory_t ext,
                                                   const hipExternalMemoryBufferDesc *desc)
{
    if (g_hip_fail_get_mapped > 0) {
        g_hip_fail_get_mapped--;
        return hipErrorInvalidValue;
    }
    if (g_sim_hip) {
        (void)ext;
        size_t sz = desc && desc->size ? (size_t)desc->size : 64;
        *devPtr = malloc(sz);
        return *devPtr ? hipSuccess : hipErrorOutOfMemory;
    }
    return __real_hipExternalMemoryGetMappedBuffer(devPtr, ext, desc);
}

hipError_t __real_hipDestroyExternalMemory(hipExternalMemory_t ext);
hipError_t __wrap_hipDestroyExternalMemory(hipExternalMemory_t ext)
{
    if (g_sim_hip) {
        free(ext);
        return hipSuccess;
    }
    return __real_hipDestroyExternalMemory(ext);
}

/* ---- DRM / VA wrappers ---- */
int __real_drmGetDevice(int fd, drmDevicePtr *device);
int __wrap_drmGetDevice(int fd, drmDevicePtr *device)
{
    if (g_drm_fail_get_dev > 0) {
        g_drm_fail_get_dev--;
        return -1;
    }
    if (g_sim_va) {
        (void)fd;
        drmDevicePtr dr = __real_calloc(1, sizeof(*dr));
        drmPciBusInfoPtr pci = __real_calloc(1, sizeof(*pci));
        dr->bustype = DRM_BUS_PCI;
        pci->domain = 0;
        pci->bus = 3;
        pci->dev = 0;
        pci->func = 0;
        dr->businfo.pci = pci;
        *device = dr;
        return 0;
    }
    return __real_drmGetDevice(fd, device);
}

void __real_drmFreeDevice(drmDevicePtr *device);
void __wrap_drmFreeDevice(drmDevicePtr *device)
{
    if (g_sim_va) {
        if (device && *device) {
            free((*device)->businfo.pci);
            free(*device);
            *device = NULL;
        }
        return;
    }
    __real_drmFreeDevice(device);
}

VADisplay __real_vaGetDisplayDRM(int fd);
VADisplay __wrap_vaGetDisplayDRM(int fd)
{
    if (g_va_fail_get_dpy > 0) {
        g_va_fail_get_dpy--;
        return NULL;
    }
    if (g_sim_va) {
        (void)fd;
        return (VADisplay)&g_dummy_va_dpy;
    }
    return __real_vaGetDisplayDRM(fd);
}

VAStatus __real_vaInitialize(VADisplay dpy, int *major, int *minor);
VAStatus __wrap_vaInitialize(VADisplay dpy, int *major, int *minor)
{
    if (g_va_fail_init > 0) {
        g_va_fail_init--;
        return VA_STATUS_ERROR_OPERATION_FAILED;
    }
    if (g_sim_va) {
        (void)dpy;
        *major = 1;
        *minor = 20;
        return VA_STATUS_SUCCESS;
    }
    return __real_vaInitialize(dpy, major, minor);
}

VAStatus __real_vaTerminate(VADisplay dpy);
VAStatus __wrap_vaTerminate(VADisplay dpy)
{
    if (g_sim_va) {
        (void)dpy;
        return VA_STATUS_SUCCESS;
    }
    return __real_vaTerminate(dpy);
}

static uint32_t g_last_va_w = 64, g_last_va_h = 64, g_last_va_fourcc = VA_FOURCC_NV12;

VAStatus __real_vaCreateSurfaces(VADisplay dpy, unsigned int format, unsigned int w, unsigned int h,
                                 VASurfaceID *surfaces, unsigned int num_surfaces,
                                 VASurfaceAttrib *attribs, unsigned int num_attribs);
VAStatus __wrap_vaCreateSurfaces(VADisplay dpy, unsigned int format, unsigned int w, unsigned int h,
                                 VASurfaceID *surfaces, unsigned int num_surfaces,
                                 VASurfaceAttrib *attribs, unsigned int num_attribs)
{
    if (g_va_fail_create_surf > 0) {
        g_va_fail_create_surf--;
        return VA_STATUS_ERROR_ALLOCATION_FAILED;
    }
    if (g_sim_va) {
        (void)dpy;
        (void)format;
        g_last_va_w = w;
        g_last_va_h = h;
        g_last_va_fourcc = VA_FOURCC_NV12;
        for (unsigned int i = 0; i < num_attribs; i++) {
            if (attribs[i].type == VASurfaceAttribPixelFormat)
                g_last_va_fourcc = (uint32_t)attribs[i].value.value.i;
        }
        for (unsigned int i = 0; i < num_surfaces; i++)
            surfaces[i] = 100 + i;
        return VA_STATUS_SUCCESS;
    }
    return __real_vaCreateSurfaces(dpy, format, w, h, surfaces, num_surfaces, attribs, num_attribs);
}

VAStatus __real_vaDestroySurfaces(VADisplay dpy, VASurfaceID *surfaces, int num_surfaces);
VAStatus __wrap_vaDestroySurfaces(VADisplay dpy, VASurfaceID *surfaces, int num_surfaces)
{
    if (g_sim_va) {
        (void)dpy;
        (void)surfaces;
        (void)num_surfaces;
        return VA_STATUS_SUCCESS;
    }
    return __real_vaDestroySurfaces(dpy, surfaces, num_surfaces);
}

VAStatus __real_vaSyncSurface(VADisplay dpy, VASurfaceID render_target);
VAStatus __wrap_vaSyncSurface(VADisplay dpy, VASurfaceID render_target)
{
    if (g_va_fail_sync_surf > 0) {
        g_va_fail_sync_surf--;
        return VA_STATUS_ERROR_OPERATION_FAILED;
    }
    if (g_sim_va) {
        (void)dpy;
        (void)render_target;
        return VA_STATUS_SUCCESS;
    }
    return __real_vaSyncSurface(dpy, render_target);
}

VAStatus __real_vaExportSurfaceHandle(VADisplay dpy, VASurfaceID surface_id, uint32_t mem_type,
                                      uint32_t flags, void *descriptor);
VAStatus __wrap_vaExportSurfaceHandle(VADisplay dpy, VASurfaceID surface_id, uint32_t mem_type,
                                      uint32_t flags, void *descriptor)
{
    if (g_va_fail_export_at > 0) {
        g_va_export_calls++;
        if (g_va_fail_export_at == 1 && g_va_export_calls == 1)
            return VA_STATUS_ERROR_UNSUPPORTED_MEMORY_TYPE;
        if (g_va_fail_export_at == 2)
            return VA_STATUS_ERROR_UNSUPPORTED_MEMORY_TYPE;
    }
    if (g_sim_va) {
        (void)dpy;
        (void)surface_id;
        (void)mem_type;
        (void)flags;
        VADRMPRIMESurfaceDescriptor *d = (VADRMPRIMESurfaceDescriptor *)descriptor;
        memset(d, 0, sizeof(*d));
        uint32_t pitch = g_last_va_w * 4;
        uint32_t sz = g_va_export_tiny_size ? 16 : (pitch * g_last_va_h * 2);
        int fd = g_va_export_neg_fd ? -1 : make_memfd(sz);
        d->width = g_last_va_w;
        d->height = g_last_va_h;
        d->num_objects = 1;
        d->objects[0].fd = fd;
        d->objects[0].size = sz;
        d->objects[0].drm_format_modifier = DRM_FORMAT_MOD_LINEAR;
        if (g_last_va_fourcc == VA_FOURCC_NV12 && !g_va_export_single_plane) {
            d->num_layers = 2;
            d->layers[0].num_planes = 1;
            d->layers[0].object_index[0] = 0;
            d->layers[0].offset[0] = 0;
            d->layers[0].pitch[0] = g_last_va_w;
            d->layers[1].num_planes = 1;
            d->layers[1].object_index[0] = 0;
            d->layers[1].offset[0] = g_last_va_w * g_last_va_h;
            d->layers[1].pitch[0] = g_last_va_w;
        }
        else if (g_last_va_fourcc == VA_FOURCC_I420) {
            d->num_layers = 3;
            for (int i = 0; i < 3; i++) {
                d->layers[i].num_planes = 1;
                d->layers[i].object_index[0] = 0;
                d->layers[i].offset[0] = (uint32_t)i * g_last_va_w * g_last_va_h / 2;
                d->layers[i].pitch[0] = i == 0 ? g_last_va_w : g_last_va_w / 2;
            }
            d->layers[1].offset[0] = g_last_va_w * g_last_va_h;
            d->layers[2].offset[0] = g_last_va_w * g_last_va_h * 5 / 4;
        }
        else {
            d->num_layers = 1;
            d->layers[0].num_planes = 1;
            d->layers[0].object_index[0] = 0;
            d->layers[0].offset[0] = 0;
            d->layers[0].pitch[0] = pitch;
        }
        return VA_STATUS_SUCCESS;
    }
    return __real_vaExportSurfaceHandle(dpy, surface_id, mem_type, flags, descriptor);
}

/* ---- Internal VA seam hooks ---- */
NvVaStatus __real_nv_va_surface_desc(const NvVaSurface *s, NvVaSurfaceDesc *out);
NvVaStatus __wrap_nv_va_surface_desc(const NvVaSurface *s, NvVaSurfaceDesc *out)
{
    if (g_hook_va_desc_mode == 1)
        return NV_VA_ERR_IO;
    NvVaStatus st = __real_nv_va_surface_desc(s, out);
    if (st != NV_VA_OK)
        return st;
    if (g_hook_va_desc_mode == 2)
        out->plane_count = 3;
    else if (g_hook_va_desc_mode == 3)
        out->planes[0].pitch = 1;
    else if (g_hook_va_desc_mode == 4) {
        out->plane_count = 2;
        out->planes[0].dmabuf_fd = 100;
        out->planes[0].size = UINT32_MAX;
        out->planes[1].dmabuf_fd = 101;
        out->planes[1].size = UINT32_MAX;
    }
    else if (g_hook_va_desc_mode == 5) {
        out->plane_count = 1;
    }
    else if (g_hook_va_desc_mode == 6) {
        out->planes[0].dmabuf_fd = -1;
    }
    return st;
}

NvVaStatus __real_nv_va_surface_hip_acquire(NvVaSurface *s, void **dev_ptr, uint32_t plane);
NvVaStatus __wrap_nv_va_surface_hip_acquire(NvVaSurface *s, void **dev_ptr, uint32_t plane)
{
    g_hook_hip_acquire_calls++;
    if (g_hook_hip_acquire_mode == 1)
        return NV_VA_ERR_IMPORT;
    if (g_hook_hip_acquire_mode == 2) {
        *dev_ptr = NULL;
        return NV_VA_OK;
    }
    if (g_hook_hip_acquire_mode == 3 && g_hook_hip_acquire_calls >= 2)
        return NV_VA_ERR_IMPORT;
    return __real_nv_va_surface_hip_acquire(s, dev_ptr, plane);
}

NvVaStatus __real_nv_va_surface_map_cpu(NvVaSurface *s, void **addr, uint32_t plane);
NvVaStatus __wrap_nv_va_surface_map_cpu(NvVaSurface *s, void **addr, uint32_t plane)
{
    if (g_hook_map_cpu_mode == 1)
        return NV_VA_ERR_IO;
    if (g_hook_map_cpu_mode == 2) {
        *addr = NULL;
        return NV_VA_OK;
    }
    return __real_nv_va_surface_map_cpu(s, addr, plane);
}

NvVaStatus __real_nv_va_surface_sync_for_cpu(NvVaSurface *s);
NvVaStatus __wrap_nv_va_surface_sync_for_cpu(NvVaSurface *s)
{
    if (g_hook_sync_cpu_fail)
        return NV_VA_ERR_IO;
    return __real_nv_va_surface_sync_for_cpu(s);
}

NvVaStatus __real_nv_va_surface_sync_for_device(NvVaSurface *s);
NvVaStatus __wrap_nv_va_surface_sync_for_device(NvVaSurface *s)
{
    if (g_hook_sync_dev_fail)
        return NV_VA_ERR_IO;
    return __real_nv_va_surface_sync_for_device(s);
}

NvVaStatus __real_nv_va_backend_create(uint32_t gpu_id, const char *drm_device, NvVaBackend **out);
NvVaStatus __wrap_nv_va_backend_create(uint32_t gpu_id, const char *drm_device, NvVaBackend **out)
{
    if (g_hook_backend_create_fail)
        return NV_VA_ERR_IO;
    return __real_nv_va_backend_create(gpu_id, drm_device, out);
}

NvVaStatus __real_nv_va_surface_from_dmabuf(NvVaBackend *b, int fd, const NvVaSurfaceDesc *desc,
                                            NvVaSurface **out);
NvVaStatus __wrap_nv_va_surface_from_dmabuf(NvVaBackend *b, int fd, const NvVaSurfaceDesc *desc,
                                            NvVaSurface **out)
{
    if (g_hook_from_dmabuf_fail)
        return NV_VA_ERR_IO;
    return __real_nv_va_surface_from_dmabuf(b, fd, desc, out);
}

/* ---- GBM / EGL wrappers ---- */
static EGLDisplay mock_get_platform_display_ext(EGLenum platform, void *native_display,
                                                const EGLint *attrib_list)
{
    (void)platform;
    (void)native_display;
    (void)attrib_list;
    if (g_egl_fail_platform_dpy)
        return EGL_NO_DISPLAY;
    return (EGLDisplay)&g_dummy_egl_dpy;
}

static EGLImageKHR mock_create_image_khr(EGLDisplay dpy, EGLContext ctx, EGLenum target,
                                         EGLClientBuffer buf, const EGLint *attribs)
{
    (void)dpy;
    (void)ctx;
    (void)target;
    (void)buf;
    (void)attribs;
    if (g_egl_create_img_fail_count > 0) {
        g_egl_create_img_fail_count--;
        return EGL_NO_IMAGE_KHR;
    }
    return (EGLImageKHR)&g_dummy_egl_img;
}

static EGLBoolean mock_destroy_image_khr(EGLDisplay dpy, EGLImageKHR img)
{
    (void)dpy;
    (void)img;
    return EGL_TRUE;
}

struct gbm_device *__real_gbm_create_device(int fd);
struct gbm_device *__wrap_gbm_create_device(int fd)
{
    if (g_egl_fail_gbm)
        return NULL;
    if (g_sim_egl) {
        (void)fd;
        return (struct gbm_device *)&g_dummy_gbm;
    }
    return __real_gbm_create_device(fd);
}

void __real_gbm_device_destroy(struct gbm_device *gbm);
void __wrap_gbm_device_destroy(struct gbm_device *gbm)
{
    if (g_sim_egl) {
        (void)gbm;
        return;
    }
    __real_gbm_device_destroy(gbm);
}

__eglMustCastToProperFunctionPointerType __real_eglGetProcAddress(const char *procname);
__eglMustCastToProperFunctionPointerType __wrap_eglGetProcAddress(const char *procname)
{
    if (g_sim_egl && procname) {
        if (strcmp(procname, "eglGetPlatformDisplayEXT") == 0) {
            if (g_egl_no_ext_platform)
                return NULL;
            return (__eglMustCastToProperFunctionPointerType)mock_get_platform_display_ext;
        }
        if (strcmp(procname, "eglCreateImageKHR") == 0) {
            if (g_egl_no_khr_image_procs)
                return NULL;
            return (__eglMustCastToProperFunctionPointerType)mock_create_image_khr;
        }
        if (strcmp(procname, "eglDestroyImageKHR") == 0) {
            if (g_egl_no_khr_image_procs)
                return NULL;
            return (__eglMustCastToProperFunctionPointerType)mock_destroy_image_khr;
        }
        if (strcmp(procname, "eglCreateImage") == 0) {
            if (g_egl_no_core_image_procs)
                return NULL;
            return (__eglMustCastToProperFunctionPointerType)mock_create_image_khr;
        }
        if (strcmp(procname, "eglDestroyImage") == 0) {
            if (g_egl_no_core_image_procs)
                return NULL;
            return (__eglMustCastToProperFunctionPointerType)mock_destroy_image_khr;
        }
    }
    return __real_eglGetProcAddress(procname);
}

EGLDisplay __real_eglGetPlatformDisplay(EGLenum platform, void *native_display,
                                        const EGLAttrib *attrib_list);
EGLDisplay __wrap_eglGetPlatformDisplay(EGLenum platform, void *native_display,
                                        const EGLAttrib *attrib_list)
{
    if (g_sim_egl) {
        (void)platform;
        (void)native_display;
        (void)attrib_list;
        if (g_egl_fail_platform_dpy)
            return EGL_NO_DISPLAY;
        return (EGLDisplay)&g_dummy_egl_dpy;
    }
    return __real_eglGetPlatformDisplay(platform, native_display, attrib_list);
}

EGLBoolean __real_eglInitialize(EGLDisplay dpy, EGLint *major, EGLint *minor);
EGLBoolean __wrap_eglInitialize(EGLDisplay dpy, EGLint *major, EGLint *minor)
{
    if (g_egl_fail_init)
        return EGL_FALSE;
    if (g_sim_egl) {
        (void)dpy;
        if (major)
            *major = 1;
        if (minor)
            *minor = 5;
        return EGL_TRUE;
    }
    return __real_eglInitialize(dpy, major, minor);
}

EGLBoolean __real_eglTerminate(EGLDisplay dpy);
EGLBoolean __wrap_eglTerminate(EGLDisplay dpy)
{
    if (g_sim_egl) {
        (void)dpy;
        return EGL_TRUE;
    }
    return __real_eglTerminate(dpy);
}

const char *__real_eglQueryString(EGLDisplay dpy, EGLint name);
const char *__wrap_eglQueryString(EGLDisplay dpy, EGLint name)
{
    if (g_sim_egl) {
        (void)dpy;
        (void)name;
        return g_egl_no_dmabuf_ext ? "EGL_KHR_image" : "EGL_EXT_image_dma_buf_import";
    }
    return __real_eglQueryString(dpy, name);
}

EGLBoolean __real_eglBindAPI(EGLenum api);
EGLBoolean __wrap_eglBindAPI(EGLenum api)
{
    if (g_egl_fail_bind_api)
        return EGL_FALSE;
    if (g_sim_egl) {
        (void)api;
        return EGL_TRUE;
    }
    return __real_eglBindAPI(api);
}

EGLBoolean __real_eglChooseConfig(EGLDisplay dpy, const EGLint *attribs, EGLConfig *configs,
                                  EGLint config_size, EGLint *num_config);
EGLBoolean __wrap_eglChooseConfig(EGLDisplay dpy, const EGLint *attribs, EGLConfig *configs,
                                  EGLint config_size, EGLint *num_config)
{
    if (g_egl_fail_choose_cfg)
        return EGL_FALSE;
    if (g_sim_egl) {
        (void)dpy;
        (void)attribs;
        (void)config_size;
        if (configs)
            configs[0] = (EGLConfig)&g_dummy_egl_ctx;
        if (num_config)
            *num_config = 1;
        return EGL_TRUE;
    }
    return __real_eglChooseConfig(dpy, attribs, configs, config_size, num_config);
}

EGLContext __real_eglCreateContext(EGLDisplay dpy, EGLConfig config, EGLContext share,
                                   const EGLint *attribs);
EGLContext __wrap_eglCreateContext(EGLDisplay dpy, EGLConfig config, EGLContext share,
                                   const EGLint *attribs)
{
    if (g_egl_fail_create_ctx)
        return EGL_NO_CONTEXT;
    if (g_sim_egl) {
        (void)dpy;
        (void)config;
        (void)share;
        (void)attribs;
        return (EGLContext)&g_dummy_egl_ctx;
    }
    return __real_eglCreateContext(dpy, config, share, attribs);
}

EGLBoolean __real_eglMakeCurrent(EGLDisplay dpy, EGLSurface draw, EGLSurface read, EGLContext ctx);
EGLBoolean __wrap_eglMakeCurrent(EGLDisplay dpy, EGLSurface draw, EGLSurface read, EGLContext ctx)
{
    if (g_egl_fail_make_current)
        return EGL_FALSE;
    if (g_sim_egl) {
        (void)dpy;
        (void)draw;
        (void)read;
        (void)ctx;
        return EGL_TRUE;
    }
    return __real_eglMakeCurrent(dpy, draw, read, ctx);
}

EGLint __real_eglGetError(void);
EGLint __wrap_eglGetError(void)
{
    if (g_sim_egl)
        return EGL_SUCCESS;
    return __real_eglGetError();
}

/* ---- Test sections ---- */

static void test_va_faults(void)
{
    CHECK(nvbuf_va_available() == 1, "nvbuf_va_available");
    CHECK(nvbuf_to_va_format(NVBUF_COLOR_FORMAT_RGB) == NV_VA_FORMAT_RGB, "to_va RGB");
    CHECK(nvbuf_to_va_format(NVBUF_COLOR_FORMAT_BGR) == NV_VA_FORMAT_BGR, "to_va BGR");

    NvVaBackend *b = NULL;
    /* opendir fails */
    g_fail_opendir = 1;
    CHECK(nv_va_backend_create(0, NULL, &b) == NV_VA_ERR_DEVICE_MISMATCH, "va opendir fail");

    /* open renderD fails -> skip */
    g_fail_open_render = 100;
    CHECK(nv_va_backend_create(0, NULL, &b) == NV_VA_ERR_DEVICE_MISMATCH, "va open render fail");
    g_fail_open_render = 0;

    /* bad PCI bus id string -> pci_parse fail */
    g_hip_bad_busid = 1;
    CHECK(nv_va_backend_create(0, "/fake/drm0", &b) == NV_VA_ERR_DEVICE_MISMATCH, "va bad busid");
    g_hip_bad_busid = 0;

    /* calloc fails */
    g_fail_calloc_at = 1;
    CHECK(nv_va_backend_create(0, "/fake/drm0", &b) == NV_VA_ERR_NO_MEMORY, "va calloc fail");

    /* hipSetDevice fails */
    g_hip_fail_set_dev_at = 1;
    CHECK(nv_va_backend_create(0, "/fake/drm0", &b) == NV_VA_ERR_DEVICE_MISMATCH,
          "va hipSetDevice fail");

    /* drmGetDevice fails (lines 63, 85) */
    g_drm_fail_get_dev = 1;
    CHECK(nv_va_backend_create(0, "/fake/drm0", &b) == NV_VA_ERR_DEVICE_MISMATCH,
          "va drmGetDevice fail");

    /* vaGetDisplayDRM fails */
    g_va_fail_get_dpy = 1;
    CHECK(nv_va_backend_create(0, "/fake/drm0", &b) == NV_VA_ERR_IO, "va getDisplay fail");

    /* vaInitialize fails (lines 153-155) */
    g_va_fail_init = 1;
    CHECK(nv_va_backend_create(0, "/fake/drm0", &b) == NV_VA_ERR_IO, "vaInitialize fail");

    /* Create real mock backend */
    CHECK(nv_va_backend_create(0, "/fake/drm0", &b) == NV_VA_OK && b != NULL, "va backend ok");

    /* Surface alloc faults */
    NvVaSurface *s = NULL;
    g_fail_calloc_at = 1;
    CHECK(nv_va_surface_alloc(b, 64, 64, NV_VA_FORMAT_NV12, &s) == NV_VA_ERR_NO_MEMORY,
          "va surf calloc fail");
    g_va_fail_create_surf = 1;
    CHECK(nv_va_surface_alloc(b, 64, 64, NV_VA_FORMAT_NV12, &s) == NV_VA_ERR_UNSUPPORTED,
          "vaCreateSurfaces fail");
    g_va_fail_sync_surf = 1;
    CHECK(nv_va_surface_alloc(b, 64, 64, NV_VA_FORMAT_NV12, &s) == NV_VA_ERR_IO,
          "vaSyncSurface fail");

    /* vaExportSurfaceHandle fails both */
    g_va_fail_export_at = 2;
    g_va_export_calls = 0;
    CHECK(nv_va_surface_alloc(b, 64, 64, NV_VA_FORMAT_NV12, &s) == NV_VA_ERR_IMPORT,
          "vaExport fail both");

    /* vaExportSurfaceHandle fails 1st, succeeds on composed retry + exercise RGB/BGR/default */
    g_va_fail_export_at = 1;
    g_va_export_calls = 0;
    CHECK(nv_va_surface_alloc(b, 64, 64, NV_VA_FORMAT_RGB, &s) == NV_VA_OK, "va alloc RGB retry");
    g_va_fail_export_at = 0;
    CHECK(nv_va_surface_unref(s) == NV_VA_OK, "unref RGB");

    CHECK(nv_va_surface_alloc(b, 64, 64, NV_VA_FORMAT_BGR, &s) == NV_VA_OK, "va alloc BGR");
    CHECK(nv_va_surface_unref(s) == NV_VA_OK, "unref BGR");

    CHECK(nv_va_surface_alloc(b, 64, 64, (NvVaFormat)99, &s) == NV_VA_OK, "va alloc default fmt");
    CHECK(nv_va_surface_unref(s) == NV_VA_OK, "unref default fmt");

    static const NvVaFormat extra_fmts[] = {NV_VA_FORMAT_P010, NV_VA_FORMAT_GRAY8,
                                            NV_VA_FORMAT_I420, NV_VA_FORMAT_BGRA};
    for (size_t i = 0; i < sizeof(extra_fmts) / sizeof(extra_fmts[0]); i++) {
        CHECK(nv_va_surface_alloc(b, 64, 64, extra_fmts[i], &s) == NV_VA_OK, "va alloc extra fmt");
        int efd = -1;
        NvVaSurfaceDesc ed;
        CHECK(nv_va_surface_export(s, &efd, &ed) == NV_VA_OK && efd >= 0, "va export ok");
        CHECK(nv_va_surface_unref(s) == NV_VA_OK, "unref extra fmt");
    }

    /* Export with negative fd -> hits map_cpu fd<0 (378) and unref fd<0 (347) */
    g_va_export_neg_fd = 1;
    CHECK(nv_va_surface_alloc(b, 64, 64, NV_VA_FORMAT_RGBA, &s) == NV_VA_OK, "va alloc neg fd");
    g_va_export_neg_fd = 0;
    void *addr = NULL;
    CHECK(nv_va_surface_map_cpu(s, &addr, 0) == NV_VA_ERR_IO, "map_cpu neg fd");
    CHECK(nv_va_surface_unref(s) == NV_VA_OK, "unref neg fd");

    /* Export tiny size -> triggers psz clamp in hip_acquire (line 473) */
    g_va_export_tiny_size = 1;
    CHECK(nv_va_surface_alloc(b, 64, 64, NV_VA_FORMAT_RGBA, &s) == NV_VA_OK, "va alloc tiny");
    g_va_export_tiny_size = 0;
    void *dptr = NULL;
    g_hip_fail_set_dev_at = 1;
    CHECK(nv_va_surface_hip_acquire(s, &dptr, 0) == NV_VA_ERR_DEVICE_MISMATCH,
          "hip_acquire setdev fail");
    g_hip_fail_import = 1;
    CHECK(nv_va_surface_hip_acquire(s, &dptr, 0) == NV_VA_ERR_IMPORT, "hip_acquire import fail");
    g_hip_fail_get_mapped = 1;
    CHECK(nv_va_surface_hip_acquire(s, &dptr, 0) == NV_VA_ERR_IMPORT,
          "hip_acquire get_mapped fail");
    CHECK(nv_va_surface_hip_acquire(s, &dptr, 0) == NV_VA_OK && dptr != NULL,
          "hip_acquire tiny ok");

    /* ref / unref > 0 (lines 329-330, 338) */
    CHECK(nv_va_surface_ref(s) == NV_VA_OK, "va_surface_ref");
    CHECK(nv_va_surface_unref(s) == NV_VA_OK, "va_surface_unref ref>0");

    /* map_cpu mmap fail, ioctl fail (rollback), unmap_cpu munmap fail & bad addr, unref while
     * mapped */
    g_fail_mmap = 1;
    CHECK(nv_va_surface_map_cpu(s, &addr, 0) == NV_VA_ERR_IO, "map_cpu mmap fail");
    g_ioctl_mode = 2;
    CHECK(nv_va_surface_map_cpu(s, &addr, 0) == NV_VA_ERR_IO, "map_cpu ioctl fail");
    g_ioctl_mode = 1;
    CHECK(nv_va_surface_map_cpu(s, &addr, 0) == NV_VA_OK && addr != NULL, "map_cpu ok");
    CHECK(nv_va_surface_unmap_cpu(s, (uint8_t *)addr + 1) == NV_VA_ERR_BAD_ARG,
          "unmap_cpu bad addr");
    g_fail_munmap = 1;
    CHECK(nv_va_surface_unmap_cpu(s, addr) == NV_VA_ERR_IO, "unmap_cpu munmap fail");
    CHECK(nv_va_surface_unmap_cpu(s, addr) == NV_VA_OK, "unmap_cpu ok");
    CHECK(nv_va_surface_map_cpu(s, &addr, 0) == NV_VA_OK && addr != NULL, "map_cpu remap ok");
    /* Leave mapped and destroy to hit unref auto-munmap (lines 342-343) */

    /* sync_hip_device + sync_for_device + sync_for_cpu faults & success */
    g_ioctl_mode = 1;
    CHECK(nv_va_surface_sync_for_device(s) == NV_VA_OK, "sync_dev ok");
    CHECK(nv_va_surface_sync_for_cpu(s) == NV_VA_OK, "sync_cpu ok");
    g_hip_fail_get_dev_at = 1;
    CHECK(nv_va_surface_sync_for_device(s) == NV_VA_ERR_IO, "sync_dev getdev fail");
    g_hip_cur_dev = 1;
    g_hip_fail_set_dev_at = 1;
    CHECK(nv_va_surface_sync_for_device(s) == NV_VA_ERR_IO, "sync_dev setdev1 fail");
    g_hip_cur_dev = 1;
    g_hip_fail_set_dev_at = 2;
    CHECK(nv_va_surface_sync_for_cpu(s) == NV_VA_ERR_IO, "sync_cpu setdev2 fail");
    g_hip_cur_dev = 0;

    g_ioctl_mode = 2;
    CHECK(nv_va_surface_sync_for_device(s) == NV_VA_ERR_IO, "sync_dev ioctl fail");
    CHECK(nv_va_surface_sync_for_cpu(s) == NV_VA_ERR_IO, "sync_cpu ioctl fail");
    g_ioctl_mode = 0;

    CHECK(nv_va_surface_unref(s) == NV_VA_OK, "unref mapped va surf");

    /* nv_va_surface_from_dmabuf faults */
    int mfd = make_memfd(4096);
    NvVaSurfaceDesc desc;
    memset(&desc, 0, sizeof(desc));
    desc.plane_count = 1;
    g_fail_calloc_at = 1;
    CHECK(nv_va_surface_from_dmabuf(b, mfd, &desc, &s) == NV_VA_ERR_NO_MEMORY,
          "from_dmabuf calloc fail");
    desc.plane_count = 0;
    CHECK(nv_va_surface_from_dmabuf(b, mfd, &desc, &s) == NV_VA_ERR_BAD_ARG,
          "from_dmabuf plane_count 0");
    desc.plane_count = 1;
    g_fail_dup = 1;
    CHECK(nv_va_surface_from_dmabuf(b, mfd, &desc, &s) == NV_VA_ERR_IO, "from_dmabuf dup fail");
    close(mfd);

    /* nv_va_backend_stats ok (lines 570-571) */
    NvVaBackendStats stats;
    CHECK(nv_va_backend_stats(b, &stats) == NV_VA_OK && stats.exports > 0, "va_backend_stats ok");

    CHECK(nv_va_backend_destroy(b) == NV_VA_OK, "va_backend_destroy ok");
}

static void test_egl_faults(void)
{
    /* Forged surface for nvbuf_egl_map / nvbuf_egl_unmap invalid batch tag (lines 352, 397) */
    NvBufSurface forged;
    memset(&forged, 0, sizeof(forged));
    forged.batchSize = 1;
    forged.memType = NVBUF_MEM_CUDA_DEVICE;
    CHECK(nvbuf_egl_map(&forged, 0) == -1, "egl_map forged");
    CHECK(nvbuf_egl_unmap(&forged, 0) == -1, "egl_unmap forged");

    /* Create a real VA-backed batch of 2 */
    NvBufSurfaceCreateParams cp;
    memset(&cp, 0, sizeof(cp));
    cp.gpuId = 0;
    cp.width = 64;
    cp.height = 64;
    cp.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    cp.layout = NVBUF_LAYOUT_PITCH;
    cp.memType = NVBUF_MEM_CUDA_DEVICE;

    NvBufSurface *surf = NULL;
    CHECK(NvBufSurfaceCreate(&surf, 2, &cp) == 0 && surf != NULL, "create VA batch for EGL");
    NvBufBatch *batch = nvbuf_batch_from_pub(surf);

    /* 1. egl_ensure failure sequence BEFORE g_egl initializes */
    NvVaBackend *saved_va = batch->va_backend;
    batch->va_backend = NULL; /* drm_fd = -1 -> line 134 */
    CHECK(NvBufSurfaceMapEglImage(surf, 0) == -1, "egl_ensure drm_fd < 0");
    batch->va_backend = saved_va;

    g_fail_dup = 1; /* line 138 */
    CHECK(NvBufSurfaceMapEglImage(surf, 0) == -1, "egl_ensure dup fail");

    g_egl_fail_gbm = 1; /* lines 141-142 */
    CHECK(NvBufSurfaceMapEglImage(surf, 0) == -1, "egl_ensure gbm fail");
    g_egl_fail_gbm = 0;

    g_egl_no_ext_platform = 1;
    g_egl_fail_platform_dpy = 1; /* line 104 + lines 146-148 */
    CHECK(NvBufSurfaceMapEglImage(surf, 0) == -1, "egl_ensure platform_dpy fail");
    g_egl_fail_platform_dpy = 0;

    g_egl_fail_init = 1; /* lines 152-154 */
    CHECK(NvBufSurfaceMapEglImage(surf, 0) == -1, "egl_ensure init fail");
    g_egl_fail_init = 0;

    g_egl_no_dmabuf_ext = 1; /* lines 158-161 */
    CHECK(NvBufSurfaceMapEglImage(surf, 0) == -1, "egl_ensure no dmabuf ext");
    g_egl_no_dmabuf_ext = 0;

    g_egl_no_khr_image_procs = 1;
    g_egl_no_core_image_procs = 1; /* lines 168, 170, 172-175 */
    CHECK(NvBufSurfaceMapEglImage(surf, 0) == -1, "egl_ensure no image procs");
    g_egl_no_core_image_procs = 0;
    g_egl_no_khr_image_procs = 0;
    g_egl_no_ext_platform = 0;

    /* Let egl_ensure succeed, but fail eglBindAPI inside egl_ensure (line 114) and fail
     * newly_mapped calloc (368-369) */
    g_egl_fail_bind_api = 1;
    g_fail_calloc_at = 1;
    CHECK(NvBufSurfaceMapEglImage(surf, 0) == -1, "egl_ensure ok + bind_api fail + calloc fail");
    g_egl_fail_bind_api = 0;

    /* 2. Now g_egl is initialized! Test try_create + egl_bind_gles failures & retries */
    g_egl_create_img_fail_count = 100;
    g_egl_fail_choose_cfg = 1; /* line 119 */
    CHECK(NvBufSurfaceMapEglImage(surf, 0) == -1, "egl choose_cfg fail");
    g_egl_fail_choose_cfg = 0;

    g_egl_create_img_fail_count = 100;
    g_egl_fail_create_ctx = 1; /* line 121 */
    CHECK(NvBufSurfaceMapEglImage(surf, 0) == -1, "egl create_ctx fail");
    g_egl_fail_create_ctx = 0;

    /* First create_image fails, egl_bind_gles creates fresh context & returns 0 (line 124), second
     * create_image succeeds */
    g_egl_create_img_fail_count = 1;
    CHECK(NvBufSurfaceMapEglImage(surf, 0) == 0, "egl retry after fresh bind_gles ok");
    /* Already mapped idempotency (line 300) */
    CHECK(NvBufSurfaceMapEglImage(surf, 0) == 0, "egl map already mapped");
    CHECK(NvBufSurfaceUnMapEglImage(surf, 0) == 0, "egl unmap 0");

    /* Existing gles != NO_CONTEXT: fail eglMakeCurrent so it falls through to recreate and fails at
     * line 123 */
    g_egl_create_img_fail_count = 100;
    g_egl_fail_make_current = 1;
    CHECK(NvBufSurfaceMapEglImage(surf, 0) == -1, "egl make_current fail");
    g_egl_fail_make_current = 0;

    /* Now g_egl.gles != EGL_NO_CONTEXT: fail first 2 create_images so with_mod=0 retry runs AND
     * egl_bind_gles hits lines 108-109 */
    g_egl_create_img_fail_count = 2;
    CHECK(NvBufSurfaceMapEglImage(surf, 0) == 0, "egl retry with_mod=0 + reuse gles");
    CHECK(NvBufSurfaceUnMapEglImage(surf, 0) == 0, "egl unmap 0 again");

    /* Unsupported EGL fourcc (lines 72-73, 282) + batch rollback (line 374): item 0 valid, item 1
     * UYVY */
    surf->surfaceList[0].colorFormat = NVBUF_COLOR_FORMAT_NV12;
    surf->surfaceList[1].colorFormat = NVBUF_COLOR_FORMAT_UYVY;
    CHECK(NvBufSurfaceMapEglImage(surf, -1) == -1, "egl batch rollback on item 1 UYVY");
    surf->surfaceList[1].colorFormat = NVBUF_COLOR_FORMAT_NV12;

    /* Fail all create_image attempts on BGRA (hits fourcc_alt ARGB8888 + line 302) */
    surf->surfaceList[0].colorFormat = NVBUF_COLOR_FORMAT_BGRA;
    g_egl_create_img_fail_count = 100;
    CHECK(NvBufSurfaceMapEglImage(surf, 0) == -1, "egl BGRA all fail");
    g_egl_create_img_fail_count = 0;

    /* Exercise every color format in fourcc_from_color and fourcc_alt */
    static const NvBufSurfaceColorFormat fmts[] = {
        NVBUF_COLOR_FORMAT_YUV420,    NVBUF_COLOR_FORMAT_RGBA, NVBUF_COLOR_FORMAT_BGRA,
        NVBUF_COLOR_FORMAT_BGRx,      NVBUF_COLOR_FORMAT_ARGB, NVBUF_COLOR_FORMAT_ABGR,
        NVBUF_COLOR_FORMAT_RGB,       NVBUF_COLOR_FORMAT_BGR,  NVBUF_COLOR_FORMAT_GRAY8,
        NVBUF_COLOR_FORMAT_NV12_10LE, NVBUF_COLOR_FORMAT_NV12,
    };
    for (size_t i = 0; i < sizeof(fmts) / sizeof(fmts[0]); i++) {
        surf->surfaceList[0].colorFormat = fmts[i];
        CHECK(NvBufSurfaceMapEglImage(surf, 0) == 0, "egl map fmt");
        CHECK(NvBufSurfaceUnMapEglImage(surf, 0) == 0, "egl unmap fmt");
    }

    /* synth_uv path (lines 239-241, 248-251): NV12 with single-plane desc */
    g_hook_va_desc_mode = 5;
    surf->surfaceList[0].colorFormat = NVBUF_COLOR_FORMAT_NV12;
    CHECK(NvBufSurfaceMapEglImage(surf, 0) == 0, "egl synth_uv ok");
    CHECK(NvBufSurfaceUnMapEglImage(surf, 0) == 0, "egl synth_uv unmap");

    /* push_plane_attribs fd < 0 (lines 204, 260, 272) */
    g_hook_va_desc_mode = 6;
    CHECK(NvBufSurfaceMapEglImage(surf, 0) == -1, "egl neg fd fail");

    /* nv_va_surface_desc fail in map_one (line 317) */
    g_hook_va_desc_mode = 1;
    CHECK(NvBufSurfaceMapEglImage(surf, 0) == -1, "egl va_desc fail");
    g_hook_va_desc_mode = 0;

    CHECK(NvBufSurfaceDestroy(surf) == 0, "destroy EGL VA surf");

    /* Linear CUDA_DEVICE (contiguous -> !it->va -> line 313) */
    cp.isContiguous = true;
    CHECK(NvBufSurfaceCreate(&surf, 1, &cp) == 0, "create linear CUDA_DEVICE");
    CHECK(NvBufSurfaceMapEglImage(surf, 0) == -1, "egl map non-VA device surf");
    CHECK(NvBufSurfaceDestroy(surf) == 0, "destroy linear CUDA_DEVICE");
}

static void test_surface_core_faults(void)
{
    /* 1. MAINSTREAM_DEBUG_SURFACE_LIVE (line 229) */
    setenv("MAINSTREAM_DEBUG_SURFACE_LIVE", "1", 1);
    NvBufSurfaceCreateParams cp;
    memset(&cp, 0, sizeof(cp));
    cp.width = 16;
    cp.height = 16;
    cp.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    cp.layout = NVBUF_LAYOUT_PITCH;
    cp.memType = NVBUF_MEM_SYSTEM;
    for (int i = 0; i < 105; i++) {
        NvBufSurface *tmp = NULL;
        if (NvBufSurfaceCreate(&tmp, 1, &cp) == 0)
            NvBufSurfaceDestroy(tmp);
    }
    unsetenv("MAINSTREAM_DEBUG_SURFACE_LIVE");

    /* 2. create_on_device gpuId > INT_MAX (line 516) and alloc_linear_item hipSetDevice fail (line
     * 331) */
    NvBufSurface *surf = NULL;
    cp.memType = NVBUF_MEM_CUDA_DEVICE;
    cp.isContiguous = true;
    cp.gpuId = (uint32_t)INT_MAX + 1u;
    CHECK(NvBufSurfaceCreate(&surf, 1, &cp) == -1, "create gpuId > INT_MAX");
    cp.gpuId = 0;
    g_hip_fail_get_dev_at = 2; /* 1st in create_on_device ok, 2nd in alloc_linear_item fails */
    CHECK(NvBufSurfaceCreate(&surf, 1, &cp) == -1, "alloc_linear_item hipGetDevice fail");

    /* 3. alloc_va_item failures (lines 370, 377, 381, 385, 393, 403, 409) + MEM_DEFAULT (278) */
    cp.isContiguous = false;
    cp.memType = NVBUF_MEM_DEFAULT;
    cp.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    g_hook_backend_create_fail = 1;
    CHECK(NvBufSurfaceCreate(&surf, 1, &cp) == -1, "alloc_va_item backend fail");
    g_hook_backend_create_fail = 0;
    cp.memType = NVBUF_MEM_CUDA_DEVICE;
    g_va_fail_create_surf = 1;
    CHECK(NvBufSurfaceCreate(&surf, 1, &cp) == -1, "alloc_va_item surf alloc fail");
    g_hook_va_desc_mode = 1;
    CHECK(NvBufSurfaceCreate(&surf, 1, &cp) == -1, "alloc_va_item desc fail");
    g_hook_va_desc_mode = 2;
    CHECK(NvBufSurfaceCreate(&surf, 1, &cp) == -1, "alloc_va_item plane_count mismatch");
    g_hook_va_desc_mode = 3;
    CHECK(NvBufSurfaceCreate(&surf, 1, &cp) == -1, "alloc_va_item small pitch");
    g_hook_va_desc_mode = 4;
    CHECK(NvBufSurfaceCreate(&surf, 1, &cp) == -1, "alloc_va_item total overflow");
    g_hook_va_desc_mode = 0;
    g_hook_hip_acquire_mode = 1;
    CHECK(NvBufSurfaceCreate(&surf, 1, &cp) == -1, "alloc_va_item hip_acquire fail");
    g_hook_hip_acquire_mode = 0;

    /* 4. map_plane / unmap_plane / Map / UnMap / Sync / MemSet faults */
    NvBufSurface *va_s = NULL;
    CHECK(NvBufSurfaceCreate(&va_s, 2, &cp) == 0 && va_s != NULL, "create VA batch 2");
    NvBufBatch *va_b = nvbuf_batch_from_pub(va_s);

    /* cpu_mapped == INT_MAX (line 698) */
    va_b->items[0].cpu_mapped = INT_MAX;
    CHECK(NvBufSurfaceMap(va_s, 0, 0, NVBUF_MAP_READ) == -1, "map cpu_mapped INT_MAX");
    va_b->items[0].cpu_mapped = 0;

    /* nv_va_surface_map_cpu fail (line 710) */
    g_hook_map_cpu_mode = 1;
    CHECK(NvBufSurfaceMap(va_s, 0, 0, NVBUF_MAP_READ) == -1, "map va_map_cpu fail");

    /* NvBufSurfaceMemSet with NULL mappedAddr (line 1173) */
    g_hook_map_cpu_mode = 2;
    CHECK(NvBufSurfaceMemSet(va_s, 0, 0, 0x55) == 0, "memset null mappedAddr");
    g_hook_map_cpu_mode = 0;

    /* NvBufSurfaceMap previous_flags calloc fail (line 800) */
    g_fail_calloc_at = 1;
    CHECK(NvBufSurfaceMap(va_s, -1, 0, NVBUF_MAP_READ) == -1, "map previous_flags calloc fail");

    /* VA SyncForCpu / SyncForDevice fail (lines 1071, 1120) */
    g_hook_sync_cpu_fail = 1;
    CHECK(NvBufSurfaceSyncForCpu(va_s, 0, 0) == -1, "VA sync_for_cpu fail");
    g_hook_sync_cpu_fail = 0;
    g_hook_sync_dev_fail = 1;
    CHECK(NvBufSurfaceSyncForDevice(va_s, 0, 0) == -1, "VA sync_for_device fail");
    g_hook_sync_dev_fail = 0;

    /* Linear device_only surface (contiguous CUDA_DEVICE) */
    cp.isContiguous = true;
    cp.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    NvBufSurface *dev_s = NULL;
    CHECK(NvBufSurfaceCreate(&dev_s, 1, &cp) == 0 && dev_s != NULL, "create linear device_only");
    uint32_t orig_psize = dev_s->surfaceList[0].planeParams.psize[0];
    dev_s->surfaceList[0].planeParams.psize[0] = (uint32_t)dev_s->surfaceList[0].dataSize + 1024;
    CHECK(NvBufSurfaceMap(dev_s, 0, 0, NVBUF_MAP_READ) == -1, "map device_only psize overflow");
    dev_s->surfaceList[0].planeParams.psize[0] = orig_psize;

    g_fail_realloc_at = 1;
    CHECK(NvBufSurfaceMap(dev_s, 0, 0, NVBUF_MAP_READ) == -1, "map device_only realloc fail");

    g_hip_fail_memcpy_at = 1;
    CHECK(NvBufSurfaceMap(dev_s, 0, 0, NVBUF_MAP_READ) == -1, "map device_only D2H fail");

    /* Map READ_WRITE ok, then test SyncForCpu / SyncForDevice / UnMap hipMemcpy failures & success
     */
    CHECK(NvBufSurfaceMap(dev_s, 0, 0, NVBUF_MAP_READ_WRITE) == 0, "map device_only RW ok");
    CHECK(NvBufSurfaceSyncForCpu(dev_s, 0, 0) == 0, "sync_for_cpu RW ok");
    CHECK(NvBufSurfaceSyncForDevice(dev_s, 0, 0) == 0, "sync_for_device RW ok");
    g_hip_fail_memcpy_at = 1;
    CHECK(NvBufSurfaceSyncForCpu(dev_s, 0, 0) == -1, "sync_for_cpu D2H fail");
    g_hip_fail_memcpy_at = 1;
    CHECK(NvBufSurfaceSyncForDevice(dev_s, 0, 0) == -1, "sync_for_device H2D fail");

    /* Also exercise NV12 linear device_only with plane 0 READ (hits plane mismatch & READ skip) */
    cp.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    NvBufSurface *dev_nv12 = NULL;
    CHECK(NvBufSurfaceCreate(&dev_nv12, 1, &cp) == 0, "create linear NV12 device_only");
    CHECK(NvBufSurfaceMap(dev_nv12, 0, 0, NVBUF_MAP_READ) == 0, "map linear NV12 plane 0 READ");
    CHECK(NvBufSurfaceSyncForCpu(dev_nv12, 0, 0) == 0, "sync_for_cpu linear NV12 plane 0 READ");
    CHECK(NvBufSurfaceSyncForDevice(dev_nv12, 0, 0) == 0, "sync_for_device linear NV12 READ skip");
    CHECK(NvBufSurfaceUnMap(dev_nv12, 0, 0) == 0, "unmap linear NV12");
    CHECK(NvBufSurfaceDestroy(dev_nv12) == 0, "destroy linear NV12");
    cp.colorFormat = NVBUF_COLOR_FORMAT_RGBA;

    /* sync_linear_hip failures (lines 684, 686, 689, 1042, 1093) */
    g_hip_fail_get_dev_at = 1;
    CHECK(NvBufSurfaceSyncForCpu(dev_s, 0, 0) == -1, "sync_linear_hip getdev fail");
    g_hip_cur_dev = 1;
    g_hip_fail_set_dev_at = 1;
    CHECK(NvBufSurfaceSyncForDevice(dev_s, 0, 0) == -1, "sync_linear_hip setdev1 fail");
    g_hip_cur_dev = 1;
    g_hip_fail_set_dev_at = 2;
    CHECK(NvBufSurfaceSyncForCpu(dev_s, 0, 0) == -1, "sync_linear_hip setdev2 fail");
    g_hip_cur_dev = 0;

    /* Re-mark CPU_SHADOW_PENDING then fail UnMap H2D (lines 773, 857) */
    CHECK(NvBufSurfaceSyncForCpu(dev_s, 0, 0) == 0, "sync_for_cpu re-arm pending");
    g_hip_fail_memcpy_at = 1;
    CHECK(NvBufSurfaceUnMap(dev_s, 0, 0) == -1, "unmap device_only H2D fail");

    /* 5. NvBufSurfaceCopy faults (lines 875, 895, 916, 918, 930, 936, 945, 951, 956, 966, 976, 978)
     */
    NvBufSurface *dev_s2 = NULL;
    CHECK(NvBufSurfaceCreate(&dev_s2, 1, &cp) == 0, "create dev_s2");
    dev_s2->gpuId = 1;
    CHECK(NvBufSurfaceCopy(dev_s, dev_s2) == -1, "copy diff gpuId");
    dev_s2->gpuId = 0;

    uint32_t orig_pitch = dev_s2->surfaceList[0].planeParams.pitch[0];
    dev_s2->surfaceList[0].planeParams.pitch[0] = 1;
    CHECK(NvBufSurfaceCopy(dev_s, dev_s2) == -1, "copy pitch < row");
    dev_s2->surfaceList[0].planeParams.pitch[0] = orig_pitch;

    g_hip_fail_set_dev_at = 1;
    CHECK(NvBufSurfaceCopy(dev_s, dev_s2) == -1, "copy src hipSetDevice fail");
    g_hip_fail_set_dev_at = 2;
    CHECK(NvBufSurfaceCopy(dev_s, dev_s2) == -1, "copy dst hipSetDevice fail");

    void *saved_ptr = dev_s->surfaceList[0].dataPtr;
    dev_s->surfaceList[0].dataPtr = NULL;
    CHECK(NvBufSurfaceCopy(dev_s, dev_s2) == -1, "copy src dataPtr NULL");
    dev_s->surfaceList[0].dataPtr = saved_ptr;

    saved_ptr = dev_s2->surfaceList[0].dataPtr;
    dev_s2->surfaceList[0].dataPtr = NULL;
    CHECK(NvBufSurfaceCopy(dev_s, dev_s2) == -1, "copy dst dataPtr NULL");
    dev_s2->surfaceList[0].dataPtr = saved_ptr;

    g_hip_fail_memcpy_at = 1;
    CHECK(NvBufSurfaceCopy(dev_s, dev_s2) == -1, "copy hipMemcpy fail");

    /* VA-backed copy faults (lines 930, 945, 956) */
    cp.isContiguous = false;
    NvBufSurface *va_c1 = NULL, *va_c2 = NULL;
    CHECK(NvBufSurfaceCreate(&va_c1, 1, &cp) == 0 && NvBufSurfaceCreate(&va_c2, 1, &cp) == 0,
          "create VA copy pair");
    g_hook_hip_acquire_mode = 1;
    CHECK(NvBufSurfaceCopy(va_c1, va_c2) == -1, "copy src VA hip_acquire fail");
    g_hook_hip_acquire_mode = 3;
    g_hook_hip_acquire_calls = 0;
    CHECK(NvBufSurfaceCopy(va_c1, va_c2) == -1, "copy dst VA hip_acquire fail");
    g_hook_hip_acquire_mode = 2;
    CHECK(NvBufSurfaceCopy(va_c1, va_c2) == -1, "copy VA hip_acquire NULL ptr");
    g_hook_hip_acquire_mode = 0;
    CHECK(NvBufSurfaceDestroy(va_c1) == 0 && NvBufSurfaceDestroy(va_c2) == 0, "destroy VA copy");

    /* 6. NvBufSurfaceImport (host + device) & imported_mmap sync/copy unmap faults */
    int fd = make_memfd(64 * 64 * 4);
    NvBufSurfaceMapParams mp;
    memset(&mp, 0, sizeof(mp));
    mp.fd = (uint64_t)fd;
    mp.num_planes = 1;
    mp.layout = NVBUF_LAYOUT_PITCH;
    mp.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    mp.memType = NVBUF_MEM_SYSTEM;
    mp.scanformat = NVBUF_DISPLAYSCANFORMAT_PROGRESSIVE;
    mp.planes[0].width = 16;
    mp.planes[0].height = 16;
    mp.planes[0].pitch = 64;
    mp.planes[0].psize = 1024;

    NvBufSurface *imp1 = NULL, *imp2 = NULL;
    /* Host import calloc failures (lines 1392-1394, 1401-1406, 1219) */
    g_fail_calloc_at = 1;
    CHECK(NvBufSurfaceImport(&imp1, &mp) == -1, "host import b calloc fail");
    g_fail_calloc_at = 2;
    CHECK(NvBufSurfaceImport(&imp1, &mp) == -1, "host import items calloc fail");
    g_fail_calloc_at = 4;
    CHECK(NvBufSurfaceImport(&imp1, &mp) == -1, "host import paramex calloc fail");

    CHECK(NvBufSurfaceImport(&imp1, &mp) == 0 && imp1 != NULL, "host import 1 ok");
    CHECK(NvBufSurfaceImport(&imp2, &mp) == 0 && imp2 != NULL, "host import 2 ok");

    /* imported_sync ioctl failures in Map (743), SyncForCpu (1075), SyncForDevice (1124), Copy
     * UnMap (976, 978) */
    g_ioctl_mode = 2;
    CHECK(NvBufSurfaceMap(imp1, 0, 0, NVBUF_MAP_READ) == -1, "imported map ioctl fail");
    CHECK(NvBufSurfaceSyncForCpu(imp1, 0, 0) == -1, "imported sync_cpu ioctl fail");
    CHECK(NvBufSurfaceSyncForDevice(imp1, 0, 0) == -1, "imported sync_dev ioctl fail");
    /* In Copy(imp1, imp2): Map(imp1) calls ioctl #1, Map(imp2) calls ioctl #2, UnMap(imp1) calls
     * #3, UnMap(imp2) calls #4! */
    /* Test src UnMap fail (line 976) by copying imp1 -> dev_s (dev_s isn't mapped): ioctl #1=ok
     * (Map imp1), #2=EIO (UnMap imp1) */
    g_ioctl_mode = 3;
    g_ioctl_calls = 0;
    CHECK(NvBufSurfaceCopy(imp1, dev_s) == -1, "copy src unmap fail");
    /* Test dst UnMap fail (line 978) by copying dev_s -> imp2: ioctl #1=ok (Map imp2), #2=EIO
     * (UnMap imp2) */
    g_ioctl_mode = 3;
    g_ioctl_calls = 0;
    CHECK(NvBufSurfaceCopy(dev_s, imp2) == -1, "copy dst unmap fail");
    g_ioctl_mode = 0;

    CHECK(NvBufSurfaceDestroy(imp1) == 0 && NvBufSurfaceDestroy(imp2) == 0, "destroy host imports");

    /* Device import faults (lines 1371, 1376, 1240, 1255, 1261, 1263, 1266, 1285, 1298, 1301,
     * 1307-1317) */
    mp.memType = NVBUF_MEM_CUDA_DEVICE;
    g_ioctl_mode = 3;
    g_ioctl_calls = 0;
    CHECK(NvBufSurfaceImport(&imp1, &mp) == -1, "dev import 2nd ioctl fail");

    g_ioctl_mode = 1;
    g_fstat_huge_size = 1;
    CHECK(NvBufSurfaceImport(&imp1, &mp) == -1, "dev import huge st_size");

    /* Unsupported VA format UYVY (line 1240) */
    mp.colorFormat = NVBUF_COLOR_FORMAT_UYVY;
    mp.planes[0].pitch = 32;
    mp.planes[0].psize = 512;
    CHECK(NvBufSurfaceImport(&imp1, &mp) == -1, "dev import UYVY unsupported VA fmt");

    mp.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    mp.planes[0].pitch = 64;
    mp.planes[0].psize = 1024;
    g_fail_calloc_at = 1;
    CHECK(NvBufSurfaceImport(&imp1, &mp) == -1, "dev import b calloc fail");
    g_fail_calloc_at = 2;
    CHECK(NvBufSurfaceImport(&imp1, &mp) == -1, "dev import items calloc fail");
    g_hook_backend_create_fail = 1;
    CHECK(NvBufSurfaceImport(&imp1, &mp) == -1, "dev import backend fail");
    g_hook_backend_create_fail = 0;
    g_hook_from_dmabuf_fail = 1;
    CHECK(NvBufSurfaceImport(&imp1, &mp) == -1, "dev import from_dmabuf fail");
    g_hook_from_dmabuf_fail = 0;
    g_hook_va_desc_mode = 1;
    CHECK(NvBufSurfaceImport(&imp1, &mp) == -1, "dev import va_desc fail");
    g_hook_va_desc_mode = 0;
    mp.scanformat = (NvBufSurfaceDisplayScanFormat)99;
    CHECK(NvBufSurfaceImport(&imp1, &mp) == -1, "dev import bad scanformat");
    mp.scanformat = NVBUF_DISPLAYSCANFORMAT_PROGRESSIVE;
    g_hook_hip_acquire_mode = 1;
    CHECK(NvBufSurfaceImport(&imp1, &mp) == -1, "dev import hip_acquire fail");
    g_hook_hip_acquire_mode = 0;
    /* Device import success path (lines 1293-1296) */
    CHECK(NvBufSurfaceImport(&imp1, &mp) == 0 && imp1 != NULL, "dev import ok");
    CHECK(NvBufSurfaceDestroy(imp1) == 0, "destroy dev import");
    g_ioctl_mode = 0;
    close(fd);

    /* 7. NvBufSurfaceMapCudaBuffer faults (lines 1503, 1505-1507, 1509, 1521, 1530-1534, 1540,
     * 1549-1551, 1554) */
    g_hip_fail_get_dev_at = 1;
    CHECK(NvBufSurfaceMapCudaBuffer(va_s, -1) == -1, "map_cuda hipGetDevice fail");
    g_hip_cur_dev = 1;
    g_hip_fail_set_dev_at = 1;
    CHECK(NvBufSurfaceMapCudaBuffer(va_s, -1) == -1, "map_cuda switch hipSetDevice fail");

    /* switched = 1, item 0 succeeds, item 1 hip_acquire fails -> rollback lines 1549-1551 & restore
     * 1554 */
    g_hip_cur_dev = 1;
    g_hook_hip_acquire_mode = 3;
    g_hook_hip_acquire_calls = 0;
    CHECK(NvBufSurfaceMapCudaBuffer(va_s, -1) == -1, "map_cuda item 1 fail + rollback");
    CHECK(g_hip_cur_dev == 1, "map_cuda restored caller device");

    /* hip_acquire returns ok with NULL ptr (line 1540) */
    g_hook_hip_acquire_mode = 2;
    CHECK(NvBufSurfaceMapCudaBuffer(va_s, 0) == -1, "map_cuda null ptr break");
    g_hook_hip_acquire_mode = 0;
    g_hip_cur_dev = 0;

    /* Pinned contiguous batch (lines 1530-1534) */
    cp.memType = NVBUF_MEM_CUDA_PINNED;
    cp.isContiguous = true;
    NvBufSurface *pin_s = NULL;
    CHECK(NvBufSurfaceCreate(&pin_s, 2, &cp) == 0 && pin_s != NULL, "create pinned batch 2");
    CHECK(NvBufSurfaceMapCudaBuffer(pin_s, -1) == 0, "map_cuda pinned contiguous ok");
    CHECK(NvBufSurfaceUnMapCudaBuffer(pin_s, -1) == 0, "unmap_cuda pinned ok");
    g_hip_fail_host_devptr = 1;
    CHECK(NvBufSurfaceMapCudaBuffer(pin_s, 0) == -1, "map_cuda pinned host_devptr fail");
    CHECK(NvBufSurfaceDestroy(pin_s) == 0, "destroy pinned");

    /* Unified surface MapCudaBuffer (line 1528) */
    cp.memType = NVBUF_MEM_CUDA_UNIFIED;
    NvBufSurface *uni_s = NULL;
    CHECK(NvBufSurfaceCreate(&uni_s, 1, &cp) == 0 && uni_s != NULL, "create unified");
    CHECK(NvBufSurfaceMapCudaBuffer(uni_s, 0) == 0, "map_cuda unified ok");
    CHECK(NvBufSurfaceUnMapCudaBuffer(uni_s, 0) == 0, "unmap_cuda unified ok");
    CHECK(NvBufSurfaceDestroy(uni_s) == 0, "destroy unified");

    CHECK(NvBufSurfaceDestroy(va_s) == 0, "destroy va_s");
    CHECK(NvBufSurfaceDestroy(dev_s) == 0, "destroy dev_s");
    CHECK(NvBufSurfaceDestroy(dev_s2) == 0, "destroy dev_s2");
}

int main(void)
{
    test_va_faults();
    test_egl_faults();
    test_surface_core_faults();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvbufsurface faults: all checks passed\n");
    return 0;
}
