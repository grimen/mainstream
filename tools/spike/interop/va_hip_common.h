/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Shared helpers for packet S (VA↔HIP interop spikes).
 * Path: DESIGN.md §1 (rocDecode ExportSurface + OpaqueFd import).
 * nv_va_pci_devices_match() is the guard B1 adopts at backend create.
 */
#ifndef VA_HIP_COMMON_H
#define VA_HIP_COMMON_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <fcntl.h>
#include <time.h>
#include <unistd.h>

#include <va/va.h>
#include <va/va_drm.h>
#include <va/va_drmcommon.h>

#include <xf86drm.h>
#include <drm_fourcc.h>

#include <hip/hip_runtime_api.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CHECK_VA(expr, msg)                                                                        \
    do {                                                                                           \
        VAStatus _s = (expr);                                                                      \
        if (_s != VA_STATUS_SUCCESS) {                                                             \
            fprintf(stderr, "VA fail %s: %s\n", msg, vaErrorStr(_s));                              \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

#define CHECK_HIP(expr)                                                                            \
    do {                                                                                           \
        hipError_t _e = (expr);                                                                    \
        if (_e != hipSuccess) {                                                                    \
            fprintf(stderr, "HIP fail %s:%d: %s\n", __FILE__, __LINE__, hipGetErrorString(_e));    \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

#define CHECK(expr, msg)                                                                           \
    do {                                                                                           \
        if (!(expr)) {                                                                             \
            fprintf(stderr, "fail: %s\n", msg);                                                    \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

typedef struct {
    uint16_t domain;
    uint16_t bus;
    uint16_t dev;
    uint16_t func;
} PciBdf;

typedef struct {
    int drm_fd;
    VADisplay va_dpy;
    int hip_dev; /* bound HIP ordinal; -1 if unbound */
    char render_node[64];
    PciBdf pci;
} VaCtx;

typedef struct {
    VASurfaceID surface;
    uint32_t width, height;
    uint32_t drm_format;
    int n_planes;
    int n_objects;
    int fds[4];          /* per-plane dmabuf fd (may repeat if shared object) */
    uint32_t offsets[4]; /* plane offset within its object */
    uint32_t pitches[4];
    uint64_t sizes[4]; /* plane byte size (pitch * plane_height) */
    uint64_t modifiers[4];
    int obj_fds[4];        /* unique objects */
    uint32_t obj_sizes[4]; /* VADRMPRIMESurfaceDescriptor.objects[i].size */
    uint64_t obj_mods[4];
    int plane_object[4]; /* plane -> objects[] index */
} SurfDesc;

typedef struct {
    hipExternalMemory_t ext[4];
    int n_ext;
    void *plane_ptr[4];
    int n_planes;
} HipImport;

static inline double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e3 + (double)ts.tv_nsec / 1e6;
}

void mod_name(uint64_t modifier, char *buf, size_t n);
void pci_bdf_fmt(const PciBdf *p, char *buf, size_t n);
int pci_bdf_parse(const char *s, PciBdf *out);
int pci_bdf_equal(const PciBdf *a, const PciBdf *b);

int drm_pci_bdf(int drm_fd, PciBdf *out);
int hip_pci_bdf(int hip_dev, PciBdf *out);

/* B1 adopts this: true iff HIP gpu_id's PCI BDF equals the DRM fd's device. */
int nv_va_pci_devices_match(int gpu_id, int drm_fd);

/* HIP ordinal whose PCI BDF matches this DRM fd, or -1. */
int nv_va_hip_device_for_drm_fd(int drm_fd);

void va_ctx_open(VaCtx *c, const char *render_node);
void va_ctx_close(VaCtx *c);

/* force_linear: request DRM_FORMAT_MOD_LINEAR (rocDecode pattern). Returns 0 or VA status. */
int surf_create(VaCtx *c, uint32_t w, uint32_t h, int force_linear, SurfDesc *s);
int surf_export(VaCtx *c, SurfDesc *s);
void surf_destroy(VaCtx *c, SurfDesc *s);

int hip_import_surface(const SurfDesc *s, HipImport *out);
void hip_import_destroy(HipImport *im);

int dmabuf_sync(int fd, int start /*1=START, 0=END*/, int write);
int dmabuf_cpu_read(int fd, uint32_t object_size, uint32_t offset, void *dst, size_t n);

#ifdef __cplusplus
}
#endif
#endif /* VA_HIP_COMMON_H */
