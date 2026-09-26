/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Device-free contract test: a failed batch map must retain EGL images
 * established by an earlier MapEglImage call. Include the internal EGL
 * adapter so a fake display can exercise this state transition without DRM.
 */
#define MAINSTREAM_HAVE_VA 1
#include "../../../src/libs/surface/nvbufsurface_egl.c"

#include <stdio.h>

static int destroyed_existing;
static int destroyed_new;

static EGLImageKHR EGLAPIENTRY fake_create(EGLDisplay dpy, EGLContext ctx, EGLenum target,
                                           EGLClientBuffer buffer, const EGLint *attribs)
{
    (void)dpy;
    (void)ctx;
    (void)target;
    (void)buffer;
    (void)attribs;
    return (EGLImageKHR)(uintptr_t)0x5678;
}

static EGLBoolean EGLAPIENTRY fake_destroy(EGLDisplay dpy, EGLImageKHR image)
{
    (void)dpy;
    if (image == (EGLImageKHR)(uintptr_t)0x1234)
        destroyed_existing++;
    if (image == (EGLImageKHR)(uintptr_t)0x5678)
        destroyed_new++;
    return EGL_TRUE;
}

NvBufBatch *nvbuf_batch_from_pub(NvBufSurface *surf)
{
    return (NvBufBatch *)surf;
}

int nvbuf_va_backend_drm_fd(const NvVaBackend *backend)
{
    (void)backend;
    return -1;
}

NvVaStatus nv_va_surface_desc(const NvVaSurface *surface, NvVaSurfaceDesc *desc)
{
    (void)surface;
    memset(desc, 0, sizeof(*desc));
    desc->width = 16;
    desc->height = 16;
    desc->plane_count = 1;
    desc->planes[0].dmabuf_fd = 3;
    desc->planes[0].pitch = 64;
    return NV_VA_OK;
}

int main(void)
{
    NvBufBatch batch = {0};
    NvBufSurfaceParams params[3] = {{0}};
    NvBufItem items[3] = {{0}};
    EGLImageKHR existing = (EGLImageKHR)(uintptr_t)0x1234;

    batch.pub.batchSize = 3;
    batch.pub.memType = NVBUF_MEM_CUDA_DEVICE;
    batch.pub.surfaceList = params;
    batch.items = items;
    params[0].mappedAddr.eglImage = (void *)existing;
    params[0].colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    params[1].colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    params[2].colorFormat = NVBUF_COLOR_FORMAT_INVALID;
    items[1].va = (NvVaSurface *)(uintptr_t)0x1;
    items[2].va = (NvVaSurface *)(uintptr_t)0x1;
    g_egl.dpy = (EGLDisplay)(uintptr_t)0x1;
    g_egl.create_image = fake_create;
    g_egl.destroy_image = fake_destroy;

    if (nvbuf_egl_map(&batch.pub, -1) != -1) {
        fprintf(stderr, "invalid third surface should fail batch map\n");
        return 1;
    }
    if (params[0].mappedAddr.eglImage != (void *)existing || destroyed_existing != 0) {
        fprintf(stderr, "failed batch map destroyed a preexisting EGL image\n");
        return 1;
    }
    if (params[1].mappedAddr.eglImage != NULL || destroyed_new != 1) {
        fprintf(stderr, "failed batch map retained a newly created EGL image\n");
        return 1;
    }
    if (nvbuf_egl_unmap(&batch.pub, 0) != 0 || destroyed_existing != 1) {
        fprintf(stderr, "preexisting EGL image not owned after failure\n");
        return 1;
    }
    puts("MapEglImage batch rollback preserved existing image");
    return 0;
}
