/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * NvBufSurfaceMapEglImage — GBM/EGL import of a VA/DMABUF surface.
 * Creates a real EGLImageKHR (EGL_LINUX_DMA_BUF_EXT) with no window.
 * Contract: includes/nvbufsurface.h mappedAddr.eglImage.
 */
#define EGL_EGLEXT_PROTOTYPES
#include "nvbufsurface_priv.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <drm_fourcc.h>
#include <gbm.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>

#ifndef EGL_PLATFORM_GBM_KHR
#define EGL_PLATFORM_GBM_KHR 0x31D7
#endif

typedef struct NvEglCtx {
    int drm_fd;
    struct gbm_device *gbm;
    EGLDisplay dpy;
    EGLContext gles;
    PFNEGLCREATEIMAGEKHRPROC create_image;
    PFNEGLDESTROYIMAGEKHRPROC destroy_image;
} NvEglCtx;

static pthread_mutex_t g_egl_mu = PTHREAD_MUTEX_INITIALIZER;
static NvEglCtx g_egl;

static int egl_index_ok(const NvBufSurface *s, int index)
{
    return s && (index == -1 || (index >= 0 && (uint32_t)index < s->batchSize));
}

static uint32_t fourcc_from_color(NvBufSurfaceColorFormat fmt)
{
    switch (fmt) {
        case NVBUF_COLOR_FORMAT_NV12:
        case NVBUF_COLOR_FORMAT_NV12_ER:
        case NVBUF_COLOR_FORMAT_NV12_709:
        case NVBUF_COLOR_FORMAT_NV12_709_ER:
            return DRM_FORMAT_NV12;
        case NVBUF_COLOR_FORMAT_YUV420:
        case NVBUF_COLOR_FORMAT_YUV420_ER:
            return DRM_FORMAT_YUV420;
        case NVBUF_COLOR_FORMAT_RGBA:
        case NVBUF_COLOR_FORMAT_RGBx:
            return DRM_FORMAT_ABGR8888;
        case NVBUF_COLOR_FORMAT_BGRA:
            return DRM_FORMAT_ARGB8888;
        case NVBUF_COLOR_FORMAT_BGRx:
            return DRM_FORMAT_XRGB8888;
        case NVBUF_COLOR_FORMAT_ARGB:
            return DRM_FORMAT_BGRA8888;
        case NVBUF_COLOR_FORMAT_ABGR:
            return DRM_FORMAT_RGBA8888;
        case NVBUF_COLOR_FORMAT_RGB:
            return DRM_FORMAT_BGR888;
        case NVBUF_COLOR_FORMAT_BGR:
            return DRM_FORMAT_RGB888;
        case NVBUF_COLOR_FORMAT_GRAY8:
            return DRM_FORMAT_R8;
        case NVBUF_COLOR_FORMAT_NV12_10LE:
            return DRM_FORMAT_P010;
        default:
            return 0;
    }
}

static uint32_t fourcc_alt(uint32_t fourcc)
{
    switch (fourcc) {
        case DRM_FORMAT_ABGR8888:
            return DRM_FORMAT_ARGB8888;
        case DRM_FORMAT_ARGB8888:
            return DRM_FORMAT_ABGR8888;
        case DRM_FORMAT_XBGR8888:
            return DRM_FORMAT_XRGB8888;
        case DRM_FORMAT_XRGB8888:
            return DRM_FORMAT_XBGR8888;
        default:
            return 0;
    }
}

static int has_ext(const char *exts, const char *name)
{
    return exts && strstr(exts, name) != NULL;
}

static EGLDisplay platform_display(struct gbm_device *gbm)
{
    PFNEGLGETPLATFORMDISPLAYEXTPROC get =
        (PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");
    if (get)
        return get(EGL_PLATFORM_GBM_KHR, gbm, NULL);
    return eglGetPlatformDisplay(EGL_PLATFORM_GBM_KHR, gbm, NULL);
}

static int egl_bind_gles(NvEglCtx *e)
{
    if (e->gles && e->gles != EGL_NO_CONTEXT) {
        if (eglMakeCurrent(e->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, e->gles))
            return 0;
    }
    if (!eglBindAPI(EGL_OPENGL_ES_API))
        return -1;
    const EGLint cfg_attrs[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_NONE};
    EGLConfig cfg;
    EGLint n = 0;
    if (!eglChooseConfig(e->dpy, cfg_attrs, &cfg, 1, &n) || n < 1)
        return -1;
    const EGLint ctx_attrs[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
    e->gles = eglCreateContext(e->dpy, cfg, EGL_NO_CONTEXT, ctx_attrs);
    if (e->gles == EGL_NO_CONTEXT)
        return -1;
    if (!eglMakeCurrent(e->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, e->gles))
        return -1;
    return 0;
}

static int egl_ensure(int drm_fd)
{
    if (g_egl.dpy && g_egl.dpy != EGL_NO_DISPLAY && g_egl.create_image && g_egl.destroy_image)
        return 0;
    if (drm_fd < 0)
        return -1;

    int fd = dup(drm_fd);
    if (fd < 0)
        return -1;
    struct gbm_device *gbm = gbm_create_device(fd);
    if (!gbm) {
        close(fd);
        return -1;
    }
    EGLDisplay dpy = platform_display(gbm);
    if (dpy == EGL_NO_DISPLAY) {
        gbm_device_destroy(gbm);
        close(fd);
        return -1;
    }
    EGLint maj = 0, min = 0;
    if (!eglInitialize(dpy, &maj, &min)) {
        gbm_device_destroy(gbm);
        close(fd);
        return -1;
    }
    const char *exts = eglQueryString(dpy, EGL_EXTENSIONS);
    if (!has_ext(exts, "EGL_EXT_image_dma_buf_import")) {
        eglTerminate(dpy);
        gbm_device_destroy(gbm);
        close(fd);
        return -1;
    }
    PFNEGLCREATEIMAGEKHRPROC create =
        (PFNEGLCREATEIMAGEKHRPROC)eglGetProcAddress("eglCreateImageKHR");
    PFNEGLDESTROYIMAGEKHRPROC destroy =
        (PFNEGLDESTROYIMAGEKHRPROC)eglGetProcAddress("eglDestroyImageKHR");
    if (!create)
        create = (PFNEGLCREATEIMAGEKHRPROC)eglGetProcAddress("eglCreateImage");
    if (!destroy)
        destroy = (PFNEGLDESTROYIMAGEKHRPROC)eglGetProcAddress("eglDestroyImage");
    if (!create || !destroy) {
        eglTerminate(dpy);
        gbm_device_destroy(gbm);
        close(fd);
        return -1;
    }

    g_egl.drm_fd = fd;
    g_egl.gbm = gbm;
    g_egl.dpy = dpy;
    g_egl.gles = EGL_NO_CONTEXT;
    g_egl.create_image = create;
    g_egl.destroy_image = destroy;
    (void)egl_bind_gles(&g_egl);
    return 0;
}

static int push_plane_attribs(EGLint *a, int *n, int max, uint32_t plane, int fd, EGLint offset,
                              EGLint pitch, uint64_t modifier, int with_mod)
{
    static const EGLint fd_attr[] = {EGL_DMA_BUF_PLANE0_FD_EXT, EGL_DMA_BUF_PLANE1_FD_EXT,
                                     EGL_DMA_BUF_PLANE2_FD_EXT, EGL_DMA_BUF_PLANE3_FD_EXT};
    static const EGLint off_attr[] = {EGL_DMA_BUF_PLANE0_OFFSET_EXT, EGL_DMA_BUF_PLANE1_OFFSET_EXT,
                                      EGL_DMA_BUF_PLANE2_OFFSET_EXT, EGL_DMA_BUF_PLANE3_OFFSET_EXT};
    static const EGLint pitch_attr[] = {EGL_DMA_BUF_PLANE0_PITCH_EXT, EGL_DMA_BUF_PLANE1_PITCH_EXT,
                                        EGL_DMA_BUF_PLANE2_PITCH_EXT, EGL_DMA_BUF_PLANE3_PITCH_EXT};
    static const EGLint mod_lo[] = {
        EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT, EGL_DMA_BUF_PLANE1_MODIFIER_LO_EXT,
        EGL_DMA_BUF_PLANE2_MODIFIER_LO_EXT, EGL_DMA_BUF_PLANE3_MODIFIER_LO_EXT};
    static const EGLint mod_hi[] = {
        EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT, EGL_DMA_BUF_PLANE1_MODIFIER_HI_EXT,
        EGL_DMA_BUF_PLANE2_MODIFIER_HI_EXT, EGL_DMA_BUF_PLANE3_MODIFIER_HI_EXT};
    if (plane >= 4 || fd < 0)
        return -1;
    if (*n + 8 >= max)
        return -1;
    a[(*n)++] = fd_attr[plane];
    a[(*n)++] = fd;
    a[(*n)++] = off_attr[plane];
    a[(*n)++] = offset;
    a[(*n)++] = pitch_attr[plane];
    a[(*n)++] = pitch;
    if (with_mod) {
        a[(*n)++] = mod_lo[plane];
        a[(*n)++] = (EGLint)(modifier & 0xffffffffu);
        a[(*n)++] = mod_hi[plane];
        a[(*n)++] = (EGLint)(modifier >> 32);
    }
    return 0;
}

static int fill_attribs(EGLint *a, int max, const NvVaSurfaceDesc *d, uint32_t fourcc, int with_mod)
{
    int n = 0;
    if (max < 8)
        return -1;
    a[n++] = EGL_WIDTH;
    a[n++] = (EGLint)d->width;
    a[n++] = EGL_HEIGHT;
    a[n++] = (EGLint)d->height;
    a[n++] = EGL_LINUX_DRM_FOURCC_EXT;
    a[n++] = (EGLint)fourcc;
    uint32_t npl = d->plane_count;
    if (npl == 0)
        return -1;
    /* NV12/P010 advertised as one object: synthesize chroma from Y pitch*height. */
    int synth_uv = 0;
    if (npl == 1 && (fourcc == DRM_FORMAT_NV12 || fourcc == DRM_FORMAT_P010) &&
        d->planes[0].dmabuf_fd >= 0) {
        synth_uv = 1;
        npl = 2;
    }
    for (uint32_t p = 0; p < npl && p < 4; p++) {
        int fd;
        EGLint off, pitch;
        uint64_t mod;
        if (synth_uv && p == 1) {
            fd = d->planes[0].dmabuf_fd;
            off = (EGLint)(d->planes[0].pitch * d->height);
            pitch = (EGLint)d->planes[0].pitch;
            mod = d->planes[0].modifier;
        }
        else {
            fd = d->planes[p].dmabuf_fd;
            off = (EGLint)d->planes[p].offset;
            pitch = (EGLint)d->planes[p].pitch;
            mod = d->planes[p].modifier;
        }
        if (push_plane_attribs(a, &n, max, p, fd, off, pitch, mod, with_mod) != 0)
            return -1;
    }
    if (n + 1 >= max)
        return -1;
    a[n++] = EGL_NONE;
    return n;
}

static EGLImageKHR try_create(const NvVaSurfaceDesc *d, uint32_t fourcc, int with_mod)
{
    EGLint attribs[64];
    if (fill_attribs(attribs, 64, d, fourcc, with_mod) < 0)
        return EGL_NO_IMAGE_KHR;
    (void)eglGetError();
    EGLImageKHR img =
        g_egl.create_image(g_egl.dpy, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, NULL, attribs);
    if (img && img != EGL_NO_IMAGE_KHR)
        return img;
    if (egl_bind_gles(&g_egl) == 0) {
        (void)eglGetError();
        img = g_egl.create_image(g_egl.dpy, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, NULL, attribs);
        if (img && img != EGL_NO_IMAGE_KHR)
            return img;
    }
    return EGL_NO_IMAGE_KHR;
}

static EGLImageKHR create_from_desc(const NvVaSurfaceDesc *d, NvBufSurfaceColorFormat fmt)
{
    uint32_t fourcc = fourcc_from_color(fmt);
    if (!fourcc || d->plane_count == 0)
        return EGL_NO_IMAGE_KHR;
    uint32_t candidates[2] = {fourcc, fourcc_alt(fourcc)};
    int n = candidates[1] ? 2 : 1;
    for (int i = 0; i < n; i++) {
        EGLImageKHR img = try_create(d, candidates[i], 1);
        if (img && img != EGL_NO_IMAGE_KHR)
            return img;
        img = try_create(d, candidates[i], 0);
        if (img && img != EGL_NO_IMAGE_KHR)
            return img;
    }
    return EGL_NO_IMAGE_KHR;
}

static int map_one(NvBufBatch *b, uint32_t i)
{
    NvBufSurfaceParams *sp = &b->pub.surfaceList[i];
    if (sp->mappedAddr.eglImage)
        return 0;
#ifdef MAINSTREAM_HAVE_VA
    NvBufItem *it = &b->items[i];
    if (!it->va)
        return -1;
    NvVaSurfaceDesc d;
    memset(&d, 0, sizeof(d));
    if (nv_va_surface_desc(it->va, &d) != NV_VA_OK)
        return -1;
    EGLImageKHR img = create_from_desc(&d, sp->colorFormat);
    if (!img || img == EGL_NO_IMAGE_KHR)
        return -1;
    sp->mappedAddr.eglImage = (void *)img;
    return 0;
#else
    (void)b;
    (void)i;
    return -1;
#endif
}

static int unmap_one(NvBufBatch *b, uint32_t i)
{
    NvBufSurfaceParams *sp = &b->pub.surfaceList[i];
    if (!sp->mappedAddr.eglImage)
        return -1;
    if (g_egl.dpy && g_egl.destroy_image) {
        EGLImageKHR img = (EGLImageKHR)sp->mappedAddr.eglImage;
        (void)g_egl.destroy_image(g_egl.dpy, img);
    }
    sp->mappedAddr.eglImage = NULL;
    return 0;
}

int nvbuf_egl_map(NvBufSurface *surf, int index)
{
    if (!egl_index_ok(surf, index))
        return -1;
    if (surf->memType == NVBUF_MEM_SYSTEM || surf->memType == NVBUF_MEM_CUDA_PINNED ||
        surf->memType == NVBUF_MEM_CUDA_UNIFIED)
        return -1;
    NvBufBatch *b = nvbuf_batch_from_pub(surf);
    if (!b)
        return -1;
#ifdef MAINSTREAM_HAVE_VA
    int drm_fd = nvbuf_va_backend_drm_fd(b->va_backend);
#else
    int drm_fd = -1;
    (void)b;
#endif
    pthread_mutex_lock(&g_egl_mu);
    if (egl_ensure(drm_fd) != 0) {
        pthread_mutex_unlock(&g_egl_mu);
        return -1;
    }
    uint32_t lo = (index == -1) ? 0 : (uint32_t)index;
    uint32_t hi = (index == -1) ? surf->batchSize : (uint32_t)index + 1;
    unsigned char *newly_mapped = calloc((size_t)(hi - lo), sizeof(*newly_mapped));
    if (!newly_mapped) {
        pthread_mutex_unlock(&g_egl_mu);
        return -1;
    }
    int rc = 0;
    for (uint32_t i = lo; i < hi; i++) {
        int already_mapped = b->pub.surfaceList[i].mappedAddr.eglImage != NULL;
        if (map_one(b, i) != 0) {
            rc = -1;
            break;
        }
        newly_mapped[i - lo] = !already_mapped;
    }
    if (rc != 0) {
        for (uint32_t i = lo; i < hi; i++) {
            if (newly_mapped[i - lo])
                (void)unmap_one(b, i);
        }
    }
    free(newly_mapped);
    pthread_mutex_unlock(&g_egl_mu);
    return rc;
}

int nvbuf_egl_unmap(NvBufSurface *surf, int index)
{
    if (!egl_index_ok(surf, index))
        return -1;
    NvBufBatch *b = nvbuf_batch_from_pub(surf);
    if (!b)
        return -1;
    uint32_t lo = (index == -1) ? 0 : (uint32_t)index;
    uint32_t hi = (index == -1) ? surf->batchSize : (uint32_t)index + 1;
    pthread_mutex_lock(&g_egl_mu);
    int any = 0, rc = 0;
    for (uint32_t i = lo; i < hi; i++) {
        if (surf->surfaceList[i].mappedAddr.eglImage)
            any = 1;
        if (unmap_one(b, i) != 0 && index != -1)
            rc = -1;
    }
    pthread_mutex_unlock(&g_egl_mu);
    if (index == -1)
        return any ? 0 : -1;
    return rc;
}
