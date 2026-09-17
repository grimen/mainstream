/* va_hip_common — shared helpers for packet S spikes.
 * Implements the DESIGN.md §1 path standalone (no B1 dependency):
 * VA display on a render node, NV12 surface alloc (linear-forced or default),
 * vaExportSurfaceHandle -> DMABUF -> hipImportExternalMemory.
 * NOTE: written against libva >= 1.22 (DRM PRIME 2 descriptors). */
#ifndef VA_HIP_COMMON_H
#define VA_HIP_COMMON_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <va/va.h>
#include <va/va_drm.h>
#include <xf86drm.h>
#include <fcntl.h>
#include <unistd.h>
#include <time.h>

#define CHECK_VA(expr, msg)                                                                        \
    do {                                                                                           \
        VAStatus _s = (expr);                                                                      \
        if (_s != VA_STATUS_SUCCESS) {                                                             \
            fprintf(stderr, "VA fail %s: %s\n", msg, vaErrorStr(_s));                              \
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
    int drm_fd;
    VADisplay va_dpy;
} VaCtx;

typedef struct {
    VASurfaceID surface;
    uint32_t width, height;
    /* exported */
    int n_planes;
    int fds[4];
    uint32_t offsets[4], pitches[4];
    uint64_t sizes[4], modifiers[4];
    uint32_t drm_format;
} SurfDesc;

static inline double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static inline void va_ctx_open(VaCtx *c, const char *render_node)
{
    c->drm_fd = open(render_node, O_RDWR);
    CHECK(c->drm_fd >= 0, "open render node");
    c->va_dpy = vaGetDisplayDRM(c->drm_fd);
    CHECK(c->va_dpy, "vaGetDisplayDRM");
    int maj, min;
    CHECK_VA(vaInitialize(c->va_dpy, &maj, &min), "vaInitialize");
    printf("VA %d.%d on %s\n", maj, min, render_node);
}

static inline void va_ctx_close(VaCtx *c)
{
    vaTerminate(c->va_dpy);
    close(c->drm_fd);
}

/* Create NV12 surface. force_linear: request DRM_FORMAT_MOD_LINEAR via
 * VASurfaceAttribDriverData'd modifier list (pattern: rocDecode vaapi_videodecoder.cpp:681). */
static inline void surf_create(VaCtx *c, uint32_t w, uint32_t h, int force_linear, SurfDesc *s)
{
    s->width = w;
    s->height = h;
    if (force_linear) {
        uint64_t mod = DRM_FORMAT_MOD_LINEAR;
        VADRMFormatModifierList mlist = {.num_modifiers = 1, .modifiers = &mod};
        VASurfaceAttribExternalBuffers ext = {.pixel_format = VA_FOURCC_NV12,
                                              .width = w,
                                              .height = h,
                                              .num_buffers = 0,
                                              .flags = VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2};
        ext.buffers = NULL;
        VASurfaceAttrib attrs[3] = {
            {.type = VASurfaceAttribMemoryType,
             .flags = VA_SURFACE_ATTRIB_SETTABLE,
             .value = {.type = VAGenericValueTypeInteger,
                       .value = {.i = VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2}}},
            {.type = VASurfaceAttribExternalBuffers,
             .flags = VA_SURFACE_ATTRIB_SETTABLE,
             .value = {.type = VAGenericValueTypePointer, .value = {.p = &ext}}},
            {.type = VASurfaceAttribDRMFormatModifiers,
             .flags = VA_SURFACE_ATTRIB_SETTABLE,
             .value = {.type = VAGenericValueTypePointer, .value = {.p = &mlist}}},
        };
        CHECK_VA(vaCreateSurfaces(c->va_dpy, VA_RT_FORMAT_YUV420, w, h, &s->surface, 1, attrs, 3),
                 "vaCreateSurfaces(linear)");
    }
    else {
        CHECK_VA(vaCreateSurfaces(c->va_dpy, VA_RT_FORMAT_YUV420, w, h, &s->surface, 1, NULL, 0),
                 "vaCreateSurfaces(default)");
    }
}

/* Export per DESIGN.md §1 (rocDecode ExportSurface pattern). */
static inline void surf_export(VaCtx *c, SurfDesc *s)
{
    VADRMPRIMESurfaceDescriptor desc;
    CHECK_VA(vaExportSurfaceHandle(c->va_dpy, s->surface, VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2,
                                   VA_EXPORT_SURFACE_SEPARATE_LAYERS | VA_EXPORT_SURFACE_READ_WRITE,
                                   &desc),
             "vaExportSurfaceHandle");
    s->drm_format = desc.drm_format;
    CHECK(desc.num_layers >= 1 && desc.num_layers <= 2, "layers NV12");
    int layer = 0; /* NV12 separate layers: Y then UV (or single-layer with 2 planes) */
    s->n_planes = 0;
    for (uint32_t p = 0; p < desc.layers[layer].num_planes && p < 4; p++) {
        uint32_t obj = desc.layers[layer].object_index[p];
        s->fds[s->n_planes] = desc.objects[obj].fd;
        s->offsets[s->n_planes] = desc.layers[layer].offset[p];
        s->pitches[s->n_planes] = desc.layers[layer].pitch[p];
        s->modifiers[s->n_planes] = desc.objects[obj].drm_format_modifier;
        uint64_t sz =
            (uint64_t)desc.layers[layer].pitch[p] * ((p == 0) ? s->height : (s->height + 1) / 2);
        s->sizes[s->n_planes++] = sz;
    }
}

static inline void surf_destroy(VaCtx *c, SurfDesc *s)
{
    for (int i = 0; i < s->n_planes; i++)
        close(s->fds[i]);
    vaDestroySurfaces(c->va_dpy, &s->surface, 1);
}
#endif
