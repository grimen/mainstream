/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract fault-injection & edge-case tests for nvvideoconvert
 * (convert.c, convert_vpp.c, gstnvvideoconvert.c, plugin.c).
 */
#define _GNU_SOURCE
#include <assert.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <gst/allocators/gstdmabuf.h>
#include <gst/base/gstbasetransform.h>
#include <gst/gst.h>
#include <gst/video/video.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "convert.h"
#include "gstnvvideoconvert.h"
#include "nvbufsurface.h"
#include "nvbufsurface_priv.h"

#ifdef MAINSTREAM_TEST_HAVE_VA
#include <drm_fourcc.h>
#include <va/va.h>
#include <va/va_drm.h>
#include <va/va_drmcommon.h>
#include <va/va_vpp.h>
#define GST_USE_UNSTABLE_API
#include <gst/va/gstva.h>
#endif

/* ---- Linker --wrap fault-injection state ---- */

static int g_fail_buffer_map = 0;
static int g_fail_video_frame_map_at = 0;
static int g_fail_video_info_set_format = 0;
static int g_fail_sync_for_cpu = 0;
static int g_fail_surf_map = 0;
static int g_fail_surf_unmap = 0;
static int g_fail_sync_for_device = 0;
static int g_fail_surf_create_at = 0;
static int g_fail_surf_create_mask = 0; /* bitmask of create attempts */
static int g_surf_create_call = 0;
static int g_fail_surf_copy = 0;
static int g_fail_surf_ref_at = 0;
static int g_fail_surf_import = 0;
static int g_fake_surf_import_ok = 0;
static int g_fail_get_map_params = 0;
static int g_bad_pitch_map_params = 0;
static int g_fake_map_params = 0;
static int g_fake_map_fd = -1;
static int g_fail_dup = 0;
static int g_fail_dmabuf_alloc = 0;
static int g_fail_dmabuf_get_fd = 0;
static int g_fail_add_video_meta = 0;
static int g_force_va_buf_vpp_ok = 0;
static int g_force_va_to_surf_ok = 0;
static int g_force_hip_surf_ok = 0;
static int g_corrupt_out_planes = 0; /* 1=wrong num_planes, 2=height too big */

#ifdef MAINSTREAM_TEST_HAVE_VA
static int g_fake_va_desc_mode = 0; /* 0=real, 1=good linear, 2=bad pitch */
static int g_fake_va_desc_fd = -1;
static int g_fake_va_mode = 0; /* 1=fake all libva + gstva */
static int g_fake_open_dev_dri = 0;
static int g_fake_va_dpy_null = 0;
static int g_fake_va_get_dpy_null = 0;
static int g_fail_va_init = 0;
static int g_fake_va_max_ep = 4;
static int g_fail_va_query_ep = 0;
static int g_no_vpp_ep = 0;
static int g_fail_va_create_cfg = 0;
static int g_fail_va_create_ctx = 0;
static int g_fail_va_create_buf = 0;
static int g_fail_va_create_surf_at = 0;
static int g_fail_va_create_surf_all = 0;
static int g_fail_va_create_surf_mask = 0;
static int g_va_create_surf_call = 0;
static int g_fail_va_map_buf_at = 0;
static int g_fail_va_unmap_buf = 0;
static int g_fail_va_begin_pic = 0;
static int g_fail_va_render_pic = 0;
static int g_fail_va_end_pic = 0;
static int g_fail_va_sync_surf_at = 0;
static int g_fail_va_derive_img_at = 0;
static int g_fake_img_num_planes = -1;
static uint32_t g_fake_img_data_size = 0;
static int g_fail_va_export_at = 0;
static int g_export_tiled_first = 0;
static int g_export_bad_obj_idx = 0;
static int g_fail_lseek = 0;
static int g_fail_fstat = 0;
static int g_fail_fcntl_dup = 0;
static VASurfaceID g_fake_gst_va_surf = 100;
static GstVaDisplay *g_fake_gst_va_display = NULL;
static int g_fake_dpy_storage = 77;
static guint8 g_fake_va_pixels[64 * 64 * 4];
static VAProcPipelineParameterBuffer g_fake_vpp_param;
static VASurfaceID g_next_surf_id = 200;
static int g_fake_open_fds[8];
static int g_fake_open_fd_count = 0;
#endif

static void reset_hooks(void)
{
    g_fail_buffer_map = 0;
    g_fail_video_frame_map_at = 0;
    g_fail_video_info_set_format = 0;
    g_fail_sync_for_cpu = 0;
    g_fail_surf_map = 0;
    g_fail_surf_unmap = 0;
    g_fail_sync_for_device = 0;
    g_fail_surf_create_at = 0;
    g_fail_surf_create_mask = 0;
    g_surf_create_call = 0;
    g_fail_surf_copy = 0;
    g_fail_surf_ref_at = 0;
    g_fail_surf_import = 0;
    g_fake_surf_import_ok = 0;
    g_fail_get_map_params = 0;
    g_bad_pitch_map_params = 0;
    g_fake_map_params = 0;
    g_fail_dup = 0;
    g_fail_dmabuf_alloc = 0;
    g_fail_dmabuf_get_fd = 0;
    g_fail_add_video_meta = 0;
    g_force_va_buf_vpp_ok = 0;
    g_force_va_to_surf_ok = 0;
    g_force_hip_surf_ok = 0;
    g_corrupt_out_planes = 0;
#ifdef MAINSTREAM_TEST_HAVE_VA
    g_fake_va_desc_mode = 0;
    g_fake_va_mode = 0;
    g_fake_open_dev_dri = 0;
    g_fake_va_dpy_null = 0;
    g_fake_va_get_dpy_null = 0;
    g_fail_va_init = 0;
    g_fake_va_max_ep = 4;
    g_fail_va_query_ep = 0;
    g_no_vpp_ep = 0;
    g_fail_va_create_cfg = 0;
    g_fail_va_create_ctx = 0;
    g_fail_va_create_buf = 0;
    g_fail_va_create_surf_at = 0;
    g_fail_va_create_surf_all = 0;
    g_fail_va_create_surf_mask = 0;
    g_va_create_surf_call = 0;
    g_fail_va_map_buf_at = 0;
    g_fail_va_unmap_buf = 0;
    g_fail_va_begin_pic = 0;
    g_fail_va_render_pic = 0;
    g_fail_va_end_pic = 0;
    g_fail_va_sync_surf_at = 0;
    g_fail_va_derive_img_at = 0;
    g_fake_img_num_planes = -1;
    g_fake_img_data_size = 0;
    g_fail_va_export_at = 0;
    g_export_tiled_first = 0;
    g_export_bad_obj_idx = 0;
    g_fail_lseek = 0;
    g_fail_fstat = 0;
    g_fail_fcntl_dup = 0;
    g_fake_gst_va_surf = 100;
#endif
}

/* ---- Linker --wrap implementations ---- */

extern gboolean __real_gst_buffer_map(GstBuffer *buffer, GstMapInfo *info, GstMapFlags flags);
gboolean __wrap_gst_buffer_map(GstBuffer *buffer, GstMapInfo *info, GstMapFlags flags)
{
    if (g_fail_buffer_map > 0) {
        g_fail_buffer_map--;
        return FALSE;
    }
    return __real_gst_buffer_map(buffer, info, flags);
}

extern gboolean __real_gst_video_frame_map(GstVideoFrame *frame, const GstVideoInfo *info,
                                           GstBuffer *buffer, GstMapFlags flags);
gboolean __wrap_gst_video_frame_map(GstVideoFrame *frame, const GstVideoInfo *info,
                                    GstBuffer *buffer, GstMapFlags flags)
{
    if (g_fail_video_frame_map_at > 0 && --g_fail_video_frame_map_at == 0)
        return FALSE;
    return __real_gst_video_frame_map(frame, info, buffer, flags);
}

extern gboolean __real_gst_video_info_set_format(GstVideoInfo *info, GstVideoFormat format,
                                                 guint width, guint height);
gboolean __wrap_gst_video_info_set_format(GstVideoInfo *info, GstVideoFormat format, guint width,
                                          guint height)
{
    if (g_fail_video_info_set_format > 0) {
        g_fail_video_info_set_format--;
        return FALSE;
    }
    return __real_gst_video_info_set_format(info, format, width, height);
}

extern int __real_NvBufSurfaceSyncForCpu(NvBufSurface *surf, int index, int plane);
int __wrap_NvBufSurfaceSyncForCpu(NvBufSurface *surf, int index, int plane)
{
    if (g_fail_sync_for_cpu > 0) {
        g_fail_sync_for_cpu--;
        return -1;
    }
    int rc = __real_NvBufSurfaceSyncForCpu(surf, index, plane);
    return (rc != 0 && surf && surf->memType == NVBUF_MEM_CUDA_DEVICE) ? 0 : rc;
}

extern int __real_NvBufSurfaceMap(NvBufSurface *surf, int index, int plane,
                                  NvBufSurfaceMemMapFlags type);
int __wrap_NvBufSurfaceMap(NvBufSurface *surf, int index, int plane, NvBufSurfaceMemMapFlags type)
{
    if (g_fail_surf_map > 0) {
        g_fail_surf_map--;
        return -1;
    }
    return __real_NvBufSurfaceMap(surf, index, plane, type);
}

extern int __real_NvBufSurfaceUnMap(NvBufSurface *surf, int index, int plane);
int __wrap_NvBufSurfaceUnMap(NvBufSurface *surf, int index, int plane)
{
    int rc = __real_NvBufSurfaceUnMap(surf, index, plane);
    if (g_fail_surf_unmap > 0) {
        g_fail_surf_unmap--;
        return -1;
    }
    return rc;
}

extern int __real_NvBufSurfaceSyncForDevice(NvBufSurface *surf, int index, int plane);
int __wrap_NvBufSurfaceSyncForDevice(NvBufSurface *surf, int index, int plane)
{
    if (g_fail_sync_for_device > 0) {
        g_fail_sync_for_device--;
        return -1;
    }
    int rc = __real_NvBufSurfaceSyncForDevice(surf, index, plane);
    return (rc != 0 && surf && surf->memType == NVBUF_MEM_CUDA_DEVICE) ? 0 : rc;
}

extern int __real_NvBufSurfaceCreate(NvBufSurface **surf, uint32_t batchSize,
                                     NvBufSurfaceCreateParams *createParams);
int __wrap_NvBufSurfaceCreate(NvBufSurface **surf, uint32_t batchSize,
                              NvBufSurfaceCreateParams *createParams)
{
    int idx = g_surf_create_call++;
    if (g_fail_surf_create_mask & (1 << idx))
        return -1;
    if (g_fail_surf_create_at > 0 && --g_fail_surf_create_at == 0)
        return -1;
    /* On CPU-only hosts without ROCm, allow CUDA_DEVICE create for fault tests by allocating
     * SYSTEM and tagging memType = CUDA_DEVICE when real create fails. */
    int rc = __real_NvBufSurfaceCreate(surf, batchSize, createParams);
    if (rc != 0 && createParams && createParams->memType == NVBUF_MEM_CUDA_DEVICE &&
        g_fail_surf_create_mask == 0 && g_fail_surf_create_at == 0) {
        NvBufSurfaceCreateParams sp = *createParams;
        sp.memType = NVBUF_MEM_SYSTEM;
        if (__real_NvBufSurfaceCreate(surf, batchSize, &sp) == 0) {
            (*surf)->memType = NVBUF_MEM_CUDA_DEVICE;
            return 0;
        }
    }
    return rc;
}

extern int __real_NvBufSurfaceCopy(NvBufSurface *srcSurf, NvBufSurface *dstSurf);
int __wrap_NvBufSurfaceCopy(NvBufSurface *srcSurf, NvBufSurface *dstSurf)
{
    if (g_fail_surf_copy > 0) {
        g_fail_surf_copy--;
        return -1;
    }
    int rc = __real_NvBufSurfaceCopy(srcSurf, dstSurf);
    return (rc != 0 && dstSurf && dstSurf->memType == NVBUF_MEM_CUDA_DEVICE) ? 0 : rc;
}

extern int __real_nvbuf_surface_ref_internal(NvBufSurface *surf);
int __wrap_nvbuf_surface_ref_internal(NvBufSurface *surf)
{
    if (g_fail_surf_ref_at > 0 && --g_fail_surf_ref_at == 0)
        return -1;
    return __real_nvbuf_surface_ref_internal(surf);
}

extern int __real_NvBufSurfaceImport(NvBufSurface **surf, const NvBufSurfaceMapParams *params);
int __wrap_NvBufSurfaceImport(NvBufSurface **surf, const NvBufSurfaceMapParams *params)
{
    if (g_fail_surf_import > 0) {
        g_fail_surf_import--;
        return -1;
    }
    if (g_fake_surf_import_ok) {
        NvBufSurfaceCreateParams p = {0};
        p.width = params->planes[0].width ? params->planes[0].width : 16;
        p.height = params->planes[0].height ? params->planes[0].height : 16;
        p.colorFormat = params->colorFormat;
        p.layout = NVBUF_LAYOUT_PITCH;
        p.memType = NVBUF_MEM_SYSTEM;
        if (__real_NvBufSurfaceCreate(surf, 1, &p) == 0) {
            (*surf)->memType = NVBUF_MEM_CUDA_DEVICE;
            (*surf)->numFilled = 1;
            return 0;
        }
        return -1;
    }
    return __real_NvBufSurfaceImport(surf, params);
}

extern int __real_NvBufSurfaceGetMapParams(const NvBufSurface *surf, int index,
                                           NvBufSurfaceMapParams *params);
int __wrap_NvBufSurfaceGetMapParams(const NvBufSurface *surf, int index,
                                    NvBufSurfaceMapParams *params)
{
    if (g_fail_get_map_params > 0) {
        g_fail_get_map_params--;
        return -1;
    }
    if (g_fake_map_params) {
        memset(params, 0, sizeof *params);
        params->fd = (uint64_t)g_fake_map_fd;
        params->totalSize = 4096;
        params->num_planes = 1;
        params->planes[0].offset = 0;
        params->planes[0].pitch = g_bad_pitch_map_params ? ((uint32_t)G_MAXINT + 1u) : 64u;
        return 0;
    }
    int rc = __real_NvBufSurfaceGetMapParams(surf, index, params);
    if (rc == 0 && g_bad_pitch_map_params)
        params->planes[0].pitch = (uint32_t)G_MAXINT + 1u;
    return rc;
}

extern int __real_dup(int oldfd);
int __wrap_dup(int oldfd)
{
    if (g_fail_dup > 0) {
        g_fail_dup--;
        return -1;
    }
    return __real_dup(oldfd);
}

extern GstMemory *__real_gst_dmabuf_allocator_alloc(GstAllocator *allocator, gint fd, gsize size);
GstMemory *__wrap_gst_dmabuf_allocator_alloc(GstAllocator *allocator, gint fd, gsize size)
{
    if (g_fail_dmabuf_alloc > 0) {
        g_fail_dmabuf_alloc--;
        return NULL;
    }
    return __real_gst_dmabuf_allocator_alloc(allocator, fd, size);
}

extern gint __real_gst_dmabuf_memory_get_fd(GstMemory *mem);
gint __wrap_gst_dmabuf_memory_get_fd(GstMemory *mem)
{
    if (g_fail_dmabuf_get_fd > 0) {
        g_fail_dmabuf_get_fd--;
        return -1;
    }
    return __real_gst_dmabuf_memory_get_fd(mem);
}

extern GstVideoMeta *__real_gst_buffer_add_video_meta_full(GstBuffer *buffer,
                                                           GstVideoFrameFlags flags,
                                                           GstVideoFormat format, guint width,
                                                           guint height, guint n_planes,
                                                           const gsize offset[GST_VIDEO_MAX_PLANES],
                                                           const gint stride[GST_VIDEO_MAX_PLANES]);
GstVideoMeta *__wrap_gst_buffer_add_video_meta_full(GstBuffer *buffer, GstVideoFrameFlags flags,
                                                    GstVideoFormat format, guint width,
                                                    guint height, guint n_planes,
                                                    const gsize offset[GST_VIDEO_MAX_PLANES],
                                                    const gint stride[GST_VIDEO_MAX_PLANES])
{
    if (g_fail_add_video_meta > 0) {
        g_fail_add_video_meta--;
        return NULL;
    }
    return __real_gst_buffer_add_video_meta_full(buffer, flags, format, width, height, n_planes,
                                                 offset, stride);
}

extern gboolean __real_gst_nv_convert_va_buffer_vpp(GstBuffer *inbuf, const GstVideoInfo *in_info,
                                                    GstBuffer *outbuf, const GstVideoInfo *out_info,
                                                    const GstNvCrop *src_crop,
                                                    const GstNvCrop *dst_crop, gint interpolation,
                                                    gint flip, gboolean allow_odd);
gboolean __wrap_gst_nv_convert_va_buffer_vpp(GstBuffer *inbuf, const GstVideoInfo *in_info,
                                             GstBuffer *outbuf, const GstVideoInfo *out_info,
                                             const GstNvCrop *src_crop, const GstNvCrop *dst_crop,
                                             gint interpolation, gint flip, gboolean allow_odd)
{
    if (g_force_va_buf_vpp_ok > 0) {
        g_force_va_buf_vpp_ok--;
        return TRUE;
    }
    return __real_gst_nv_convert_va_buffer_vpp(inbuf, in_info, outbuf, out_info, src_crop, dst_crop,
                                               interpolation, flip, allow_odd);
}

extern gboolean __real_gst_nv_convert_va_buffer_to_surface(GstNvConvertVaCache *cache,
                                                           GstBuffer *inbuf,
                                                           const GstVideoInfo *in_info,
                                                           NvBufSurface *out, guint out_idx);
gboolean __wrap_gst_nv_convert_va_buffer_to_surface(GstNvConvertVaCache *cache, GstBuffer *inbuf,
                                                    const GstVideoInfo *in_info, NvBufSurface *out,
                                                    guint out_idx)
{
    if (g_force_va_to_surf_ok > 0) {
        g_force_va_to_surf_ok--;
        return TRUE;
    }
    return __real_gst_nv_convert_va_buffer_to_surface(cache, inbuf, in_info, out, out_idx);
}

extern gboolean
__real_gst_nv_convert_surface_hip_scratch(GstNvHipScratch *scratch, NvBufSurface *in, guint in_idx,
                                          NvBufSurface *out, guint out_idx,
                                          const GstNvCrop *src_crop, const GstNvCrop *dst_crop,
                                          gint interpolation, gint flip, gboolean allow_odd);
gboolean __wrap_gst_nv_convert_surface_hip_scratch(GstNvHipScratch *scratch, NvBufSurface *in,
                                                   guint in_idx, NvBufSurface *out, guint out_idx,
                                                   const GstNvCrop *src_crop,
                                                   const GstNvCrop *dst_crop, gint interpolation,
                                                   gint flip, gboolean allow_odd)
{
    if (g_force_hip_surf_ok > 0) {
        g_force_hip_surf_ok--;
        if (g_corrupt_out_planes == 1)
            out->surfaceList[out_idx].planeParams.num_planes = 3;
        else if (g_corrupt_out_planes == 2) {
            out->surfaceList[out_idx].planeParams.num_planes = 1;
            out->surfaceList[out_idx].planeParams.height[0] = 9999;
        }
        else {
            out->surfaceList[out_idx].planeParams.num_planes = 1;
            out->surfaceList[out_idx].planeParams.height[0] = 16;
        }
        return TRUE;
    }
    return __real_gst_nv_convert_surface_hip_scratch(scratch, in, in_idx, out, out_idx, src_crop,
                                                     dst_crop, interpolation, flip, allow_odd);
}

#ifdef MAINSTREAM_TEST_HAVE_VA
extern NvVaStatus __real_nv_va_surface_desc(const NvVaSurface *surf, NvVaSurfaceDesc *out);
NvVaStatus __wrap_nv_va_surface_desc(const NvVaSurface *surf, NvVaSurfaceDesc *out)
{
    if (g_fake_va_desc_mode > 0) {
        memset(out, 0, sizeof *out);
        out->format = NV_VA_FORMAT_NV12;
        out->plane_count = 2;
        out->width = 16;
        out->height = 16;
        out->planes[0].dmabuf_fd = g_fake_va_desc_fd;
        out->planes[1].dmabuf_fd = g_fake_va_desc_fd;
        out->planes[0].offset = 0;
        out->planes[1].offset = 256;
        out->planes[0].pitch = g_fake_va_desc_mode == 2 ? 4 : 16;
        out->planes[1].pitch = g_fake_va_desc_mode == 2 ? 4 : 16;
        out->planes[0].modifier = DRM_FORMAT_MOD_LINEAR;
        out->planes[1].modifier = DRM_FORMAT_MOD_LINEAR;
        return NV_VA_OK;
    }
    return __real_nv_va_surface_desc(surf, out);
}

extern int __real_open(const char *path, int flags, ...);
int __wrap_open(const char *path, int flags, ...)
{
    mode_t mode = 0;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = (mode_t)va_arg(ap, int);
        va_end(ap);
    }
    if (g_fake_open_dev_dri && path && strncmp(path, "/dev/dri/", 9) == 0) {
        int pfd[2];
        if (pipe(pfd) == 0) {
            close(pfd[1]);
            if (g_fake_open_fd_count < 8)
                g_fake_open_fds[g_fake_open_fd_count++] = pfd[0];
            return pfd[0];
        }
        return -1;
    }
    return __real_open(path, flags, mode);
}

extern off_t __real_lseek(int fd, off_t offset, int whence);
off_t __wrap_lseek(int fd, off_t offset, int whence)
{
    if (g_fail_lseek > 0) {
        g_fail_lseek--;
        return 0;
    }
    if (g_fake_va_mode && whence == SEEK_END)
        return 4096;
    return __real_lseek(fd, offset, whence);
}

extern int __real_fstat(int fd, struct stat *st);
int __wrap_fstat(int fd, struct stat *st)
{
    if (g_fail_fstat > 0) {
        g_fail_fstat--;
        return -1;
    }
    return __real_fstat(fd, st);
}

extern int __real_fcntl(int fd, int cmd, ...);
int __wrap_fcntl(int fd, int cmd, ...)
{
    if (g_fail_fcntl_dup > 0 && cmd == F_DUPFD_CLOEXEC) {
        g_fail_fcntl_dup--;
        return -1;
    }
    va_list ap;
    va_start(ap, cmd);
    long arg = va_arg(ap, long);
    va_end(ap);
    return __real_fcntl(fd, cmd, arg);
}

extern VADisplay __real_vaGetDisplayDRM(int fd);
VADisplay __wrap_vaGetDisplayDRM(int fd)
{
    if (g_fake_va_mode)
        return g_fake_va_get_dpy_null ? NULL : (VADisplay)&g_fake_dpy_storage;
    return __real_vaGetDisplayDRM(fd);
}

extern VAStatus __real_vaInitialize(VADisplay dpy, int *major, int *minor);
VAStatus __wrap_vaInitialize(VADisplay dpy, int *major, int *minor)
{
    if (g_fake_va_mode) {
        if (g_fail_va_init)
            return VA_STATUS_ERROR_UNKNOWN;
        if (major)
            *major = 1;
        if (minor)
            *minor = 0;
        return VA_STATUS_SUCCESS;
    }
    return __real_vaInitialize(dpy, major, minor);
}

extern VAStatus __real_vaTerminate(VADisplay dpy);
VAStatus __wrap_vaTerminate(VADisplay dpy)
{
    if (g_fake_va_mode)
        return VA_STATUS_SUCCESS;
    return __real_vaTerminate(dpy);
}

extern int __real_vaMaxNumEntrypoints(VADisplay dpy);
int __wrap_vaMaxNumEntrypoints(VADisplay dpy)
{
    if (g_fake_va_mode)
        return g_fake_va_max_ep;
    return __real_vaMaxNumEntrypoints(dpy);
}

extern VAStatus __real_vaQueryConfigEntrypoints(VADisplay dpy, VAProfile profile,
                                                VAEntrypoint *entrypoints, int *num);
VAStatus __wrap_vaQueryConfigEntrypoints(VADisplay dpy, VAProfile profile,
                                         VAEntrypoint *entrypoints, int *num)
{
    if (g_fake_va_mode) {
        if (g_fail_va_query_ep)
            return VA_STATUS_ERROR_UNKNOWN;
        entrypoints[0] = g_no_vpp_ep ? VAEntrypointVLD : VAEntrypointVideoProc;
        *num = 1;
        return VA_STATUS_SUCCESS;
    }
    return __real_vaQueryConfigEntrypoints(dpy, profile, entrypoints, num);
}

extern VAStatus __real_vaCreateConfig(VADisplay dpy, VAProfile profile, VAEntrypoint ep,
                                      VAConfigAttrib *attribs, int num_attribs,
                                      VAConfigID *config_id);
VAStatus __wrap_vaCreateConfig(VADisplay dpy, VAProfile profile, VAEntrypoint ep,
                               VAConfigAttrib *attribs, int num_attribs, VAConfigID *config_id)
{
    if (g_fake_va_mode) {
        if (g_fail_va_create_cfg > 0) {
            g_fail_va_create_cfg--;
            return VA_STATUS_ERROR_UNKNOWN;
        }
        *config_id = 10;
        return VA_STATUS_SUCCESS;
    }
    return __real_vaCreateConfig(dpy, profile, ep, attribs, num_attribs, config_id);
}

extern VAStatus __real_vaDestroyConfig(VADisplay dpy, VAConfigID config_id);
VAStatus __wrap_vaDestroyConfig(VADisplay dpy, VAConfigID config_id)
{
    if (g_fake_va_mode)
        return VA_STATUS_SUCCESS;
    return __real_vaDestroyConfig(dpy, config_id);
}

extern VAStatus __real_vaCreateContext(VADisplay dpy, VAConfigID config_id, int pw, int ph,
                                       int flag, VASurfaceID *rt, int num_rt, VAContextID *ctx);
VAStatus __wrap_vaCreateContext(VADisplay dpy, VAConfigID config_id, int pw, int ph, int flag,
                                VASurfaceID *rt, int num_rt, VAContextID *ctx)
{
    if (g_fake_va_mode) {
        if (g_fail_va_create_ctx > 0) {
            g_fail_va_create_ctx--;
            return VA_STATUS_ERROR_UNKNOWN;
        }
        *ctx = 20;
        return VA_STATUS_SUCCESS;
    }
    return __real_vaCreateContext(dpy, config_id, pw, ph, flag, rt, num_rt, ctx);
}

extern VAStatus __real_vaDestroyContext(VADisplay dpy, VAContextID ctx);
VAStatus __wrap_vaDestroyContext(VADisplay dpy, VAContextID ctx)
{
    if (g_fake_va_mode)
        return VA_STATUS_SUCCESS;
    return __real_vaDestroyContext(dpy, ctx);
}

extern VAStatus __real_vaCreateBuffer(VADisplay dpy, VAContextID ctx, VABufferType type,
                                      unsigned int size, unsigned int num, void *data,
                                      VABufferID *buf_id);
VAStatus __wrap_vaCreateBuffer(VADisplay dpy, VAContextID ctx, VABufferType type, unsigned int size,
                               unsigned int num, void *data, VABufferID *buf_id)
{
    if (g_fake_va_mode) {
        if (g_fail_va_create_buf > 0) {
            g_fail_va_create_buf--;
            return VA_STATUS_ERROR_UNKNOWN;
        }
        *buf_id = 30;
        return VA_STATUS_SUCCESS;
    }
    return __real_vaCreateBuffer(dpy, ctx, type, size, num, data, buf_id);
}

extern VAStatus __real_vaDestroyBuffer(VADisplay dpy, VABufferID buf_id);
VAStatus __wrap_vaDestroyBuffer(VADisplay dpy, VABufferID buf_id)
{
    if (g_fake_va_mode)
        return VA_STATUS_SUCCESS;
    return __real_vaDestroyBuffer(dpy, buf_id);
}

extern VAStatus __real_vaCreateSurfaces(VADisplay dpy, unsigned int format, unsigned int w,
                                        unsigned int h, VASurfaceID *surfs, unsigned int num,
                                        VASurfaceAttrib *attribs, unsigned int num_attribs);
VAStatus __wrap_vaCreateSurfaces(VADisplay dpy, unsigned int format, unsigned int w, unsigned int h,
                                 VASurfaceID *surfs, unsigned int num, VASurfaceAttrib *attribs,
                                 unsigned int num_attribs)
{
    if (g_fake_va_mode) {
        int c = g_va_create_surf_call++;
        if (g_fail_va_create_surf_all || (g_fail_va_create_surf_mask & (1 << c)))
            return VA_STATUS_ERROR_UNKNOWN;
        if (g_fail_va_create_surf_at > 0 && --g_fail_va_create_surf_at == 0)
            return VA_STATUS_ERROR_UNKNOWN;
        for (unsigned int i = 0; i < num; i++)
            surfs[i] = g_next_surf_id++;
        return VA_STATUS_SUCCESS;
    }
    return __real_vaCreateSurfaces(dpy, format, w, h, surfs, num, attribs, num_attribs);
}

extern VAStatus __real_vaDestroySurfaces(VADisplay dpy, VASurfaceID *surfs, int num);
VAStatus __wrap_vaDestroySurfaces(VADisplay dpy, VASurfaceID *surfs, int num)
{
    if (g_fake_va_mode)
        return VA_STATUS_SUCCESS;
    return __real_vaDestroySurfaces(dpy, surfs, num);
}

extern VAStatus __real_vaMapBuffer(VADisplay dpy, VABufferID buf_id, void **pbuf);
VAStatus __wrap_vaMapBuffer(VADisplay dpy, VABufferID buf_id, void **pbuf)
{
    if (g_fake_va_mode) {
        if (g_fail_va_map_buf_at > 0 && --g_fail_va_map_buf_at == 0)
            return VA_STATUS_ERROR_UNKNOWN;
        *pbuf = (buf_id == 30) ? (void *)&g_fake_vpp_param : (void *)g_fake_va_pixels;
        return VA_STATUS_SUCCESS;
    }
    return __real_vaMapBuffer(dpy, buf_id, pbuf);
}

extern VAStatus __real_vaUnmapBuffer(VADisplay dpy, VABufferID buf_id);
VAStatus __wrap_vaUnmapBuffer(VADisplay dpy, VABufferID buf_id)
{
    if (g_fake_va_mode) {
        if (g_fail_va_unmap_buf > 0) {
            g_fail_va_unmap_buf--;
            return VA_STATUS_ERROR_UNKNOWN;
        }
        return VA_STATUS_SUCCESS;
    }
    return __real_vaUnmapBuffer(dpy, buf_id);
}

extern VAStatus __real_vaBeginPicture(VADisplay dpy, VAContextID ctx, VASurfaceID target);
VAStatus __wrap_vaBeginPicture(VADisplay dpy, VAContextID ctx, VASurfaceID target)
{
    if (g_fake_va_mode) {
        if (g_fail_va_begin_pic > 0) {
            g_fail_va_begin_pic--;
            return VA_STATUS_ERROR_UNKNOWN;
        }
        return VA_STATUS_SUCCESS;
    }
    return __real_vaBeginPicture(dpy, ctx, target);
}

extern VAStatus __real_vaRenderPicture(VADisplay dpy, VAContextID ctx, VABufferID *bufs, int n);
VAStatus __wrap_vaRenderPicture(VADisplay dpy, VAContextID ctx, VABufferID *bufs, int n)
{
    if (g_fake_va_mode) {
        if (g_fail_va_render_pic > 0) {
            g_fail_va_render_pic--;
            return VA_STATUS_ERROR_UNKNOWN;
        }
        return VA_STATUS_SUCCESS;
    }
    return __real_vaRenderPicture(dpy, ctx, bufs, n);
}

extern VAStatus __real_vaEndPicture(VADisplay dpy, VAContextID ctx);
VAStatus __wrap_vaEndPicture(VADisplay dpy, VAContextID ctx)
{
    if (g_fake_va_mode) {
        if (g_fail_va_end_pic > 0) {
            g_fail_va_end_pic--;
            return VA_STATUS_ERROR_UNKNOWN;
        }
        return VA_STATUS_SUCCESS;
    }
    return __real_vaEndPicture(dpy, ctx);
}

extern VAStatus __real_vaSyncSurface(VADisplay dpy, VASurfaceID surf);
VAStatus __wrap_vaSyncSurface(VADisplay dpy, VASurfaceID surf)
{
    if (g_fake_va_mode) {
        if (g_fail_va_sync_surf_at > 0 && --g_fail_va_sync_surf_at == 0)
            return VA_STATUS_ERROR_UNKNOWN;
        return VA_STATUS_SUCCESS;
    }
    return __real_vaSyncSurface(dpy, surf);
}

extern VAStatus __real_vaDeriveImage(VADisplay dpy, VASurfaceID surf, VAImage *img);
VAStatus __wrap_vaDeriveImage(VADisplay dpy, VASurfaceID surf, VAImage *img)
{
    if (g_fake_va_mode) {
        if (g_fail_va_derive_img_at > 0 && --g_fail_va_derive_img_at == 0)
            return VA_STATUS_ERROR_UNKNOWN;
        memset(img, 0, sizeof *img);
        img->image_id = 40;
        img->buf = 41;
        img->num_planes = g_fake_img_num_planes >= 0 ? (uint32_t)g_fake_img_num_planes : 3u;
        img->data_size = g_fake_img_data_size ? g_fake_img_data_size : sizeof(g_fake_va_pixels);
        img->pitches[0] = 64;
        img->pitches[1] = 64;
        img->pitches[2] = 64;
        img->offsets[0] = 0;
        img->offsets[1] = 1024;
        img->offsets[2] = 2048;
        return VA_STATUS_SUCCESS;
    }
    return __real_vaDeriveImage(dpy, surf, img);
}

extern VAStatus __real_vaDestroyImage(VADisplay dpy, VAImageID id);
VAStatus __wrap_vaDestroyImage(VADisplay dpy, VAImageID id)
{
    if (g_fake_va_mode)
        return VA_STATUS_SUCCESS;
    return __real_vaDestroyImage(dpy, id);
}

extern VAStatus __real_vaExportSurfaceHandle(VADisplay dpy, VASurfaceID surf, uint32_t mem_type,
                                             uint32_t flags, void *desc);
VAStatus __wrap_vaExportSurfaceHandle(VADisplay dpy, VASurfaceID surf, uint32_t mem_type,
                                      uint32_t flags, void *desc)
{
    if (g_fake_va_mode) {
        if (g_fail_va_export_at > 0 && --g_fail_va_export_at == 0)
            return VA_STATUS_ERROR_UNKNOWN;
        VADRMPRIMESurfaceDescriptor *d = (VADRMPRIMESurfaceDescriptor *)desc;
        memset(d, 0, sizeof *d);
        int pfd[2];
        assert(pipe(pfd) == 0);
        close(pfd[1]);
        d->fourcc = VA_FOURCC_NV12;
        d->width = 16;
        d->height = 16;
        d->num_objects = 1;
        d->objects[0].fd = pfd[0];
        d->objects[0].size = 4096;
        d->objects[0].drm_format_modifier =
            (g_export_tiled_first > 0) ? (g_export_tiled_first--, 1ULL) : DRM_FORMAT_MOD_LINEAR;
        d->num_layers = 1;
        d->layers[0].drm_format = DRM_FORMAT_NV12;
        d->layers[0].num_planes = 2;
        d->layers[0].object_index[0] = g_export_bad_obj_idx ? 1u : 0u;
        d->layers[0].object_index[1] = 0;
        d->layers[0].offset[0] = 0;
        d->layers[0].offset[1] = 256;
        d->layers[0].pitch[0] = 16;
        d->layers[0].pitch[1] = 16;
        return VA_STATUS_SUCCESS;
    }
    return __real_vaExportSurfaceHandle(dpy, surf, mem_type, flags, desc);
}

extern VASurfaceID __real_gst_va_buffer_get_surface(GstBuffer *buf);
VASurfaceID __wrap_gst_va_buffer_get_surface(GstBuffer *buf)
{
    if (g_fake_va_mode)
        return g_fake_gst_va_surf;
    return __real_gst_va_buffer_get_surface(buf);
}

extern GstVaDisplay *__real_gst_va_buffer_peek_display(GstBuffer *buf);
GstVaDisplay *__wrap_gst_va_buffer_peek_display(GstBuffer *buf)
{
    if (g_fake_va_mode)
        return g_fake_gst_va_display;
    return __real_gst_va_buffer_peek_display(buf);
}

extern gpointer __real_gst_va_display_get_va_dpy(GstVaDisplay *display);
gpointer __wrap_gst_va_display_get_va_dpy(GstVaDisplay *display)
{
    if (g_fake_va_mode)
        return g_fake_va_dpy_null ? NULL : (gpointer)&g_fake_dpy_storage;
    return __real_gst_va_display_get_va_dpy(display);
}
#endif

/* ---- Tests ---- */

static void test_plugin_module(void)
{
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        gst_init(NULL, NULL);
        void *h = dlopen(VIDEOCONVERT_PLUGIN_SO, RTLD_NOW | RTLD_LOCAL);
        if (!h)
            exit(1);
        typedef const GstPluginDesc *(*get_desc_fn)(void);
        typedef void (*reg_fn)(void);
        get_desc_fn gd = (get_desc_fn)dlsym(h, "gst_plugin_nvvideoconvert_get_desc");
        reg_fn rf = (reg_fn)dlsym(h, "gst_plugin_nvvideoconvert_register");
        if (!gd || !rf || !gd())
            exit(2);
        rf();
        dlclose(h);
        exit(0);
    }
    int st = 0;
    assert(waitpid(pid, &st, 0) == pid);
    assert(WIFEXITED(st) && WEXITSTATUS(st) == 0);
}

static void test_convert_c_edges(void)
{
    reset_hooks();

    /* 1. convert.c line 43: gst_buffer_map fails on sizeof(NvBufSurface) buffer */
    GstBuffer *sbuf = gst_buffer_new_allocate(NULL, sizeof(NvBufSurface), NULL);
    g_fail_buffer_map = 1;
    assert(gst_nv_convert_peek_surface(sbuf) == NULL);
    gst_buffer_unref(sbuf);

    /* 2. convert.c line 216: sample_rgb on unsupported format (BGRA) */
    GstVideoInfo bgra_info, rgba_info;
    gst_video_info_set_format(&bgra_info, GST_VIDEO_FORMAT_BGRA, 4, 4);
    gst_video_info_set_format(&rgba_info, GST_VIDEO_FORMAT_RGBA, 4, 4);
    GstBuffer *ib = gst_buffer_new_allocate(NULL, bgra_info.size, NULL);
    GstBuffer *ob = gst_buffer_new_allocate(NULL, rgba_info.size, NULL);
    GstVideoFrame inf, outf;
    assert(gst_video_frame_map(&inf, &bgra_info, ib, GST_MAP_READ));
    assert(gst_video_frame_map(&outf, &rgba_info, ob, GST_MAP_WRITE));
    assert(gst_nv_convert_frame(&inf, &outf, NULL, NULL, 0, 0, TRUE));

    /* 3. convert.c line 225: store_rgb out-of-bounds when out width == 0 and dst_crop.set */
    GstNvCrop dc = {0, 0, 1, 1, TRUE};
    outf.info.width = 0;
    assert(gst_nv_convert_frame(&inf, &outf, NULL, &dc, 0, 0, TRUE));

    gst_video_frame_unmap(&inf);
    gst_video_frame_unmap(&outf);
    gst_buffer_unref(ib);
    gst_buffer_unref(ob);
    reset_hooks();
}

#ifdef MAINSTREAM_TEST_HAVE_VA
static void run_open_display_failure_child(int mode)
{
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        reset_hooks();
        g_fake_va_mode = 1;
        g_fake_open_dev_dri = 1;
        g_setenv("MAINSTREAM_VA_RENDER", "/dev/dri/renderD128", TRUE);
        if (mode == 1)
            g_fake_va_get_dpy_null = 1;
        else if (mode == 2)
            g_fail_va_init = 1;
        else if (mode == 3)
            g_fake_va_max_ep = 0;
        else if (mode == 4)
            g_fail_va_query_ep = 1;
        else if (mode == 5)
            g_no_vpp_ep = 1;
        else if (mode == 6)
            g_fail_va_create_cfg = 99;
        assert(!gst_nv_vpp_available());
        /* Also hit gst_nv_convert_frame_vpp returning FALSE when !gst_nv_vpp_available() (771) */
        if (mode == 1) {
            GstVideoInfo vi;
            gst_video_info_set_format(&vi, GST_VIDEO_FORMAT_NV12, 16, 16);
            GstBuffer *b = gst_buffer_new_allocate(NULL, vi.size, NULL);
            GstVideoFrame f1, f2;
            gst_video_frame_map(&f1, &vi, b, GST_MAP_READ);
            gst_video_frame_map(&f2, &vi, b, GST_MAP_WRITE);
            assert(!gst_nv_convert_frame_vpp(&f1, &f2, NULL, NULL, 0, 0, TRUE));
            gst_video_frame_unmap(&f1);
            gst_video_frame_unmap(&f2);
            gst_buffer_unref(b);
        }
        exit(0);
    }
    int st = 0;
    assert(waitpid(pid, &st, 0) == pid);
    assert(WIFEXITED(st) && WEXITSTATUS(st) == 0);
}

static void test_convert_vpp_faults(void)
{
    /* 1. Exercise all open_display failure branches in fresh child processes */
    for (int m = 1; m <= 6; m++)
        run_open_display_failure_child(m);

    /* 2. Run fake-VA VPP tests in a dedicated child with fresh g_vpp state */
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        reset_hooks();
        g_fake_va_mode = 1;
        g_fake_open_dev_dri = 1;
        g_setenv("MAINSTREAM_VA_RENDER", "/dev/dri/renderD128", TRUE);
        assert(gst_nv_vpp_available());

        /* gst_nv_convert_va_cache_free(NULL) -> line 259 */
        gst_nv_convert_va_cache_free(NULL);

        /* Prepare NV12, I420, BGRA, RGBx, BGRx frames */
        GstVideoInfo nv12_i, i420_i, bgra_i, rgbx_i, bgrx_i;
        gst_video_info_set_format(&nv12_i, GST_VIDEO_FORMAT_NV12, 16, 16);
        gst_video_info_set_format(&i420_i, GST_VIDEO_FORMAT_I420, 16, 16);
        gst_video_info_set_format(&bgra_i, GST_VIDEO_FORMAT_BGRA, 16, 16);
        gst_video_info_set_format(&rgbx_i, GST_VIDEO_FORMAT_RGBx, 16, 16);
        gst_video_info_set_format(&bgrx_i, GST_VIDEO_FORMAT_BGRx, 16, 16);

        GstBuffer *b_nv12 = gst_buffer_new_allocate(NULL, nv12_i.size, NULL);
        GstBuffer *b_i420 = gst_buffer_new_allocate(NULL, i420_i.size, NULL);
        GstBuffer *b_bgra = gst_buffer_new_allocate(NULL, bgra_i.size, NULL);
        GstBuffer *b_rgbx = gst_buffer_new_allocate(NULL, rgbx_i.size, NULL);
        GstBuffer *b_bgrx = gst_buffer_new_allocate(NULL, bgrx_i.size, NULL);

        GstVideoFrame fnv12, fi420, fbgra, frgbx, fbgrx;
        gst_video_frame_map(&fnv12, &nv12_i, b_nv12, GST_MAP_READWRITE);
        gst_video_frame_map(&fi420, &i420_i, b_i420, GST_MAP_READWRITE);
        gst_video_frame_map(&fbgra, &bgra_i, b_bgra, GST_MAP_READWRITE);
        gst_video_frame_map(&frgbx, &rgbx_i, b_rgbx, GST_MAP_READWRITE);
        gst_video_frame_map(&fbgrx, &bgrx_i, b_bgrx, GST_MAP_READWRITE);

        /* Exercises fourcc_of I420/BGRA/RGBx/BGRx (44-53), flip 4 (830), flip 6 (832),
         * upload I420 (704), upload/download BGRA/RGBx (709, 744) */
        assert(gst_nv_convert_frame_vpp(&fi420, &fbgra, NULL, NULL, 0, 4, TRUE));
        assert(gst_nv_convert_frame_vpp(&frgbx, &fnv12, NULL, NULL, 0, 6, TRUE));
        assert(gst_nv_convert_frame_vpp(&fbgrx, &fbgra, NULL, NULL, 0, 0, TRUE));

        /* make_surface fallback to RGB32 (651-652), src ok + dst fail (797), src fail + dst ok
         * (799) */
        g_fail_va_create_surf_at = 1;
        assert(gst_nv_convert_frame_vpp(&fnv12, &fbgra, NULL, NULL, 0, 0, TRUE));
        g_va_create_surf_call = 0;
        g_fail_va_create_surf_mask =
            (1 << 1) | (1 << 2); /* src succeeds (0), dst fails (1,2) -> 797 */
        assert(!gst_nv_convert_frame_vpp(&fnv12, &fbgra, NULL, NULL, 0, 0, TRUE));
        g_va_create_surf_call = 0;
        g_fail_va_create_surf_mask =
            (1 << 0) | (1 << 1); /* src fails (0,1), dst succeeds (2) -> 799 */
        assert(!gst_nv_convert_frame_vpp(&fnv12, &fbgra, NULL, NULL, 0, 0, TRUE));
        g_fail_va_create_surf_mask = 0;

        /* crop > G_MAXUSHORT (790-791) */
        GstVideoFrame big_in = fnv12;
        big_in.info.width = 70000;
        big_in.info.height = 16;
        assert(!gst_nv_convert_frame_vpp(&big_in, &fnv12, NULL, NULL, 0, 0, TRUE));

        /* upload_frame failures: vaDeriveImage (693), vaMapBuffer (696-697),
         * copy_frame_plane bounds (680), copy_plane invalid (662), unsupported num_planes=0 (716)
         */
        g_fail_va_derive_img_at = 1;
        assert(!gst_nv_convert_frame_vpp(&fnv12, &fbgra, NULL, NULL, 0, 0, TRUE));
        g_fail_va_map_buf_at = 1;
        assert(!gst_nv_convert_frame_vpp(&fnv12, &fbgra, NULL, NULL, 0, 0, TRUE));
        g_fake_img_data_size = 4; /* too small -> copy_frame_plane returns -1 (680) */
        assert(!gst_nv_convert_frame_vpp(&fnv12, &fbgra, NULL, NULL, 0, 0, TRUE));
        g_fake_img_data_size = 0;
        g_fake_img_num_planes = 0; /* triggers else rc = -1 (716) */
        assert(!gst_nv_convert_frame_vpp(&fnv12, &fbgra, NULL, NULL, 0, 0, TRUE));
        g_fake_img_num_planes = -1;
        /* copy_plane wbytes <= 0 (662) via width=0 on RGBA */
        GstVideoFrame zero_w = fbgra;
        zero_w.info.width = 0;
        assert(!gst_nv_convert_frame_vpp(&zero_w, &fbgra, NULL, NULL, 0, 0, TRUE));

        /* vaCreateContext fails (812-815) */
        g_fail_va_create_ctx = 1;
        assert(!gst_nv_convert_frame_vpp(&fnv12, &fbgra, NULL, NULL, 0, 0, TRUE));

        /* vaRenderPicture fails -> else vaEndPicture (843) */
        g_fail_va_render_pic = 1;
        assert(!gst_nv_convert_frame_vpp(&fnv12, &fbgra, NULL, NULL, 0, 0, TRUE));

        /* download_frame failures: vaSyncSurface (726), vaDeriveImage (729),
         * vaMapBuffer (732-733), unsupported I420 download (750) */
        g_fail_va_sync_surf_at = 1;
        assert(!gst_nv_convert_frame_vpp(&fnv12, &fbgra, NULL, NULL, 0, 0, TRUE));
        g_fail_va_derive_img_at = 2;
        assert(!gst_nv_convert_frame_vpp(&fnv12, &fbgra, NULL, NULL, 0, 0, TRUE));
        g_fail_va_map_buf_at = 2;
        assert(!gst_nv_convert_frame_vpp(&fnv12, &fbgra, NULL, NULL, 0, 0, TRUE));
        assert(!gst_nv_convert_frame_vpp(&fnv12, &fi420, NULL, NULL, 0, 0, TRUE));

        gst_video_frame_unmap(&fnv12);
        gst_video_frame_unmap(&fi420);
        gst_video_frame_unmap(&fbgra);
        gst_video_frame_unmap(&frgbx);
        gst_video_frame_unmap(&fbgrx);

        /* ---- gst_nv_convert_va_buffer_vpp faults (887-942) ---- */
        GstElement *dummy_disp_obj = gst_element_factory_make("identity", NULL);
        g_fake_gst_va_display = (GstVaDisplay *)dummy_disp_obj;

        /* dpy == NULL -> 887 */
        g_fake_va_dpy_null = 1;
        assert(!gst_nv_convert_va_buffer_vpp(b_nv12, &nv12_i, b_bgra, &bgra_i, NULL, NULL, 0, 0,
                                             TRUE));
        g_fake_va_dpy_null = 0;

        /* crop > G_MAXUSHORT -> 901-902 */
        GstVideoInfo big_vi = nv12_i;
        big_vi.width = 70000;
        assert(!gst_nv_convert_va_buffer_vpp(b_nv12, &big_vi, b_bgra, &bgra_i, NULL, NULL, 0, 0,
                                             TRUE));

        /* vaCreateConfig fails (913), make_surface/vaCreateContext fails (917),
         * vaCreateBuffer fails (934), vaBeginPicture fails (936), vaRenderPicture fails (940),
         * gst_video_frame_map fails (942), flip 4 (929), flip 6 (931) */
        g_fail_va_create_cfg = 1;
        assert(!gst_nv_convert_va_buffer_vpp(b_nv12, &nv12_i, b_bgra, &bgra_i, NULL, NULL, 0, 0,
                                             TRUE));
        g_fail_va_create_ctx = 1;
        assert(!gst_nv_convert_va_buffer_vpp(b_nv12, &nv12_i, b_bgra, &bgra_i, NULL, NULL, 0, 0,
                                             TRUE));
        g_fail_va_create_buf = 1;
        assert(!gst_nv_convert_va_buffer_vpp(b_nv12, &nv12_i, b_bgra, &bgra_i, NULL, NULL, 0, 4,
                                             TRUE));
        g_fail_va_begin_pic = 1;
        assert(!gst_nv_convert_va_buffer_vpp(b_nv12, &nv12_i, b_bgra, &bgra_i, NULL, NULL, 0, 6,
                                             TRUE));
        g_fail_va_render_pic = 1;
        assert(!gst_nv_convert_va_buffer_vpp(b_nv12, &nv12_i, b_bgra, &bgra_i, NULL, NULL, 0, 0,
                                             TRUE));
        g_fail_video_frame_map_at = 1;
        assert(!gst_nv_convert_va_buffer_vpp(b_nv12, &nv12_i, b_bgra, &bgra_i, NULL, NULL, 0, 0,
                                             TRUE));
        GstNvCrop vpp_crop = {0, 0, 16, 16, TRUE};
        assert(gst_nv_convert_va_buffer_vpp(b_nv12, &nv12_i, b_bgra, &bgra_i, &vpp_crop, &vpp_crop,
                                            0, 0, TRUE));

        /* ---- gst_nv_convert_va_buffer_to_surface & va_target_lookup/import (126,131,280,311,
         *      321,343-361,393-422) ---- */
        GstNvConvertVaCache *cache = gst_nv_convert_va_cache_new();
        assert(!gst_nv_convert_va_buffer_to_surface(NULL, b_nv12, &nv12_i, NULL, 0));

        NvBufSurface *surf = NULL;
        NvBufSurfaceCreateParams sp = {0};
        sp.width = 16;
        sp.height = 16;
        sp.colorFormat = NVBUF_COLOR_FORMAT_NV12;
        sp.layout = NVBUF_LAYOUT_PITCH;
        sp.memType = NVBUF_MEM_SYSTEM;
        assert(__real_NvBufSurfaceCreate(&surf, 1, &sp) == 0);
        /* Wrong size -> 398 */
        assert(!gst_nv_convert_va_buffer_to_surface(cache, b_nv12, &i420_i, surf, 0));
        surf->surfaceList[0].width = 32;
        assert(!gst_nv_convert_va_buffer_to_surface(cache, b_nv12, &nv12_i, surf, 0));
        surf->surfaceList[0].width = 16;

        /* batch->items[0].va == NULL -> 410 */
        assert(!gst_nv_convert_va_buffer_to_surface(cache, b_nv12, &nv12_i, surf, 0));

        /* Inject dummy non-NULL va pointer + wrapped nv_va_surface_desc */
        int pfd[2];
        assert(pipe(pfd) == 0);
        g_fake_va_desc_fd = pfd[0];
        NvBufBatch *batch = nvbuf_batch_from_pub(surf);
        int fake_va_obj = 1;
        batch->items[0].va = (NvVaSurface *)&fake_va_obj;

        /* Bad pitch < width -> 415 */
        g_fake_va_desc_mode = 2;
        assert(!gst_nv_convert_va_buffer_to_surface(cache, b_nv12, &nv12_i, surf, 0));

        g_fake_va_desc_mode = 1;
        /* Invalid VA surface -> 419 */
        g_fake_gst_va_surf = VA_INVALID_ID;
        assert(!gst_nv_convert_va_buffer_to_surface(cache, b_nv12, &nv12_i, surf, 0));
        g_fake_gst_va_surf = 100;

        /* vaSyncSurface fails -> 422 */
        g_fail_va_sync_surf_at = 1;
        assert(!gst_nv_convert_va_buffer_to_surface(cache, b_nv12, &nv12_i, surf, 0));

        /* fstat fails -> 321 */
        g_fail_fstat = 1;
        assert(!gst_nv_convert_va_buffer_to_surface(cache, b_nv12, &nv12_i, surf, 0));

        /* fcntl(F_DUPFD_CLOEXEC) fails -> 343, 349-351, 359-361 */
        g_fail_fcntl_dup = 1;
        assert(!gst_nv_convert_va_buffer_to_surface(cache, b_nv12, &nv12_i, surf, 0));

        /* lseek returns 0 -> 280, 346-351 */
        g_fail_lseek = 1;
        assert(!gst_nv_convert_va_buffer_to_surface(cache, b_nv12, &nv12_i, surf, 0));

        /* vaCreateSurfaces fails -> 311 */
        g_fail_va_create_surf_all = 1;
        assert(!gst_nv_convert_va_buffer_to_surface(cache, b_nv12, &nv12_i, surf, 0));
        g_fail_va_create_surf_all = 0;

        /* copy_vpp_prepare failure (108-109, 123), vaMapBuffer (126), vaUnmapBuffer (131) */
        g_fail_va_create_cfg = 1;
        assert(!gst_nv_convert_va_buffer_to_surface(cache, b_nv12, &nv12_i, surf, 0));
        g_fail_va_map_buf_at = 1;
        assert(!gst_nv_convert_va_buffer_to_surface(cache, b_nv12, &nv12_i, surf, 0));
        g_fail_va_unmap_buf = 1;
        assert(!gst_nv_convert_va_buffer_to_surface(cache, b_nv12, &nv12_i, surf, 0));

        /* pfd[0] already occupies slot 0 (target_count=1). i=0..14 fill slots 1..15;
         * i=15..28 evict slots 0..13; i=29 evicts slot 14 (non-last, target_next becomes 15 ==
         * new target_count 15) and fails -> hits dense compaction (353-358) AND wrap (360)! */
        int pipes[32][2];
        for (int i = 0; i < 30; i++) {
            assert(pipe(pipes[i]) == 0);
            g_fake_va_desc_fd = pipes[i][0];
            if (i == 29)
                g_fail_lseek = 1;
            gboolean ok = gst_nv_convert_va_buffer_to_surface(cache, b_nv12, &nv12_i, surf, 0);
            assert(i == 29 ? !ok : ok);
        }
        for (int i = 0; i < 30; i++) {
            close(pipes[i][0]);
            close(pipes[i][1]);
        }
        batch->items[0].va = NULL;
        NvBufSurfaceDestroy(surf);
        close(pfd[0]);
        close(pfd[1]);
        g_fake_va_desc_mode = 0;

        /* ---- gst_nv_convert_import_va_buffer_ready faults (120, 164, 166-167, 434-437, 454,
         *      461, 472, 474-477, 483, 497, 501, 511-512, 530, 541) ---- */
        gboolean ready = FALSE;
        /* NULL inbuf (454) + wrapper gst_nv_convert_import_va_buffer (434, 437) */
        assert(!gst_nv_convert_import_va_buffer(cache, NULL, &nv12_i, 0));
        /* vaSyncSurface fails (461) */
        g_fail_va_sync_surf_at = 1;
        assert(!gst_nv_convert_import_va_buffer_ready(cache, b_nv12, &nv12_i, 0, &ready));
        /* cache == NULL + tiled modifier -> transient copy_va_to_linear_dst (120, 501) +
         * copy_va_to_linear dst fail (166-167) */
        g_export_tiled_first = 1;
        g_fail_va_map_buf_at = 1;
        assert(!gst_nv_convert_import_va_buffer_ready(NULL, b_nv12, &nv12_i, 0, &ready));
        /* vaExportSurfaceHandle 1st fails -> 497 */
        g_fail_va_export_at = 1;
        assert(!gst_nv_convert_import_va_buffer_ready(cache, b_nv12, &nv12_i, 0, &ready));

        /* copy_va_to_linear vaCreateSurfaces fails -> 164 */
        g_fail_va_create_surf_all = 1;
        assert(!gst_nv_convert_import_va_buffer_ready(cache, b_nv12, &nv12_i, 0, &ready));
        g_fail_va_create_surf_all = 0;

        /* vaExportSurfaceHandle 2nd (on linear) fails -> 511-512 */
        g_fail_va_export_at = 2;
        assert(!gst_nv_convert_import_va_buffer_ready(cache, b_nv12, &nv12_i, 0, &ready));

        /* object_index != 0 -> 530 */
        g_export_bad_obj_idx = 1;
        assert(!gst_nv_convert_import_va_buffer_ready(cache, b_nv12, &nv12_i, 0, &ready));
        g_export_bad_obj_idx = 0;

        /* NvBufSurfaceImport fails -> 541 */
        g_fail_surf_import = 1;
        assert(!gst_nv_convert_import_va_buffer_ready(cache, b_nv12, &nv12_i, 0, &ready));

        /* Cache hit: copy_va_to_linear_dst fails (472), ref fails (474), and hit succeeds (475-477)
         */
        g_fake_surf_import_ok = 1;
        g_fake_gst_va_surf = 500;
        NvBufSurface *s0 = gst_nv_convert_import_va_buffer_ready(cache, b_nv12, &nv12_i, 0, &ready);
        assert(s0 != NULL);
        g_fail_va_map_buf_at = 1;
        assert(!gst_nv_convert_import_va_buffer_ready(cache, b_nv12, &nv12_i, 0, &ready));
        g_fail_surf_ref_at = 1;
        assert(!gst_nv_convert_import_va_buffer_ready(cache, b_nv12, &nv12_i, 0, &ready));
        NvBufSurface *s0_hit =
            gst_nv_convert_import_va_buffer_ready(cache, b_nv12, &nv12_i, 0, &ready);
        assert(s0_hit == s0 && ready);
        NvBufSurfaceDestroy(s0_hit);

        /* Fill cache to VA_CACHE_CAPACITY (32) keeping s0 pinned (non-unique -> hits line 483!),
         * then import #33 to evict entry 1 */
        for (int i = 1; i < 33; i++) {
            g_fake_gst_va_surf = (VASurfaceID)(500 + i);
            NvBufSurface *si =
                gst_nv_convert_import_va_buffer_ready(cache, b_nv12, &nv12_i, 0, &ready);
            assert(si != NULL);
            NvBufSurfaceDestroy(si);
        }
        NvBufSurfaceDestroy(s0);
        gst_nv_convert_va_cache_free(cache);

        gst_object_unref(dummy_disp_obj);
        gst_buffer_unref(b_nv12);
        gst_buffer_unref(b_i420);
        gst_buffer_unref(b_bgra);
        gst_buffer_unref(b_rgbx);
        gst_buffer_unref(b_bgrx);
        exit(0);
    }
    int st = 0;
    assert(waitpid(pid, &st, 0) == pid);
    assert(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    reset_hooks();
}
#endif

static void test_element_faults(void)
{
    reset_hooks();
    GstElement *el = gst_element_factory_make("nvvideoconvert", NULL);
    assert(el);
    GObjectClass *oc = G_OBJECT_GET_CLASS(el);
    GstBaseTransformClass *btc = GST_BASE_TRANSFORM_GET_CLASS(el);

    /* 1. Invalid property IDs (221-222, 273-274) */
    GValue v = G_VALUE_INIT;
    g_value_init(&v, G_TYPE_INT);
    GParamSpec *ps = g_param_spec_int("bad", "bad", "bad", 0, 10, 0, G_PARAM_READWRITE);
    oc->set_property(G_OBJECT(el), 9999, &v, ps);
    oc->get_property(G_OBJECT(el), 9999, &v, ps);
    g_param_spec_unref(ps);
    g_value_unset(&v);

    /* 2. info_from_caps: DMA_DRM gst_video_info_set_format fails (320) */
    GstCaps *drm_caps =
        gst_caps_from_string("video/x-raw(memory:DMABuf), format=DMA_DRM, drm-format=NV12, "
                             "width=16, height=16, framerate=30/1");
    GstCaps *raw_rgba =
        gst_caps_from_string("video/x-raw, format=RGBA, width=16, height=16, framerate=30/1");
    GstCaps *nvmm_rgba = gst_caps_from_string(
        "video/x-raw(memory:NVMM), format=RGBA, width=16, height=16, framerate=30/1");
    GstCaps *dma_rgba = gst_caps_from_string(
        "video/x-raw(memory:DMABuf), format=RGBA, width=16, height=16, framerate=30/1");
    GstCaps *va_nv12 = gst_caps_from_string(
        "video/x-raw(memory:VAMemory), format=NV12, width=16, height=16, framerate=30/1");
    GstCaps *raw_bgra =
        gst_caps_from_string("video/x-raw, format=BGRA, width=16, height=16, framerate=30/1");
    GstCaps *nvmm_bgra = gst_caps_from_string(
        "video/x-raw(memory:NVMM), format=BGRA, width=16, height=16, framerate=30/1");
    GstCaps *dma_bgra = gst_caps_from_string(
        "video/x-raw(memory:DMABuf), format=BGRA, width=16, height=16, framerate=30/1");

    g_fail_video_info_set_format = 1;
    assert(!btc->set_caps(GST_BASE_TRANSFORM(el), drm_caps, raw_rgba));

    /* 3. gst_nvvideoconvert_convert: gst_video_frame_map fails on outbuf (1204-1205) */
    assert(btc->set_caps(GST_BASE_TRANSFORM(el), raw_rgba, raw_rgba));
    GstBuffer *ib = gst_buffer_new_allocate(NULL, 16 * 16 * 4, NULL);
    GstBuffer *ob = gst_buffer_new_allocate(NULL, 16 * 16 * 4, NULL);
    g_fail_video_frame_map_at = 2; /* 1st (inbuf) OK, 2nd (outbuf) fails */
    assert(btc->transform(GST_BASE_TRANSFORM(el), ib, ob) == GST_FLOW_ERROR);

    /* 4. gst_nv_convert_va_buffer_vpp returning TRUE (1197) for raw & device output */
    g_force_va_buf_vpp_ok = 1;
    assert(btc->transform(GST_BASE_TRANSFORM(el), ib, ob) == GST_FLOW_OK);

    /* 5. upload_device_output: invalid out format BGRA (619-620, 861) */
    assert(btc->set_caps(GST_BASE_TRANSFORM(el), raw_rgba, nvmm_bgra));
    g_force_va_buf_vpp_ok = 1;
    assert(btc->transform(GST_BASE_TRANSFORM(el), ib, ob) == GST_FLOW_ERROR);

    /* 6. upload_device_output: MAINSTREAM_CPU_NVMM_ALIAS=1 where BOTH creates fail (876) */
    assert(btc->set_caps(GST_BASE_TRANSFORM(el), raw_rgba, nvmm_rgba));
    g_setenv("MAINSTREAM_CPU_NVMM_ALIAS", "1", TRUE);
    g_surf_create_call = 0;
    g_fail_surf_create_mask = 0x3; /* fail 1st (CUDA_DEVICE) & 2nd (SYSTEM) */
    g_force_va_buf_vpp_ok = 1;
    assert(btc->transform(GST_BASE_TRANSFORM(el), ib, ob) == GST_FLOW_ERROR);
    g_fail_surf_create_mask = 0;
    g_unsetenv("MAINSTREAM_CPU_NVMM_ALIAS");

    /* 7. copy_raw_to_surface faults (664, 670, 680-681, 687, 689, 880-881) */
    g_fail_video_frame_map_at = 1;
    g_force_va_buf_vpp_ok = 1;
    assert(btc->transform(GST_BASE_TRANSFORM(el), ib, ob) == GST_FLOW_ERROR);

    g_fail_surf_unmap = 1;
    g_force_va_buf_vpp_ok = 1;
    assert(btc->transform(GST_BASE_TRANSFORM(el), ib, ob) == GST_FLOW_ERROR);

    g_fail_sync_for_device = 1;
    g_force_va_buf_vpp_ok = 1;
    assert(btc->transform(GST_BASE_TRANSFORM(el), ib, ob) == GST_FLOW_ERROR);

    /* Attached surface with wrong plane count -> 670; then bad pitch -> 680-681 */
    NvBufSurface *bad_out = NULL;
    NvBufSurfaceCreateParams sp = {0};
    sp.width = 16;
    sp.height = 16;
    sp.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    sp.layout = NVBUF_LAYOUT_PITCH;
    sp.memType = NVBUF_MEM_SYSTEM;
    assert(__real_NvBufSurfaceCreate(&bad_out, 1, &sp) == 0);
    bad_out->memType = NVBUF_MEM_CUDA_DEVICE;
    bad_out->numFilled = 1;
    bad_out->surfaceList[0].planeParams.num_planes = 2; /* RGBA has 1 plane -> 670 */
    GstBuffer *ob2 = gst_buffer_new_allocate(NULL, 16 * 16 * 4, NULL);
    gst_nv_convert_attach_surface(ob2, bad_out);
    g_force_va_buf_vpp_ok = 1;
    assert(btc->transform(GST_BASE_TRANSFORM(el), ib, ob2) == GST_FLOW_ERROR);
    bad_out->surfaceList[0].planeParams.num_planes = 1;
    guint32 saved_pitch = bad_out->surfaceList[0].planeParams.pitch[0];
    bad_out->surfaceList[0].planeParams.pitch[0] = 4; /* bytes(64) > dst_stride(4) -> 680-681 */
    g_force_va_buf_vpp_ok = 1;
    assert(btc->transform(GST_BASE_TRANSFORM(el), ib, ob2) == GST_FLOW_ERROR);
    bad_out->surfaceList[0].planeParams.pitch[0] = saved_pitch;

    /* 8. reuse_device_output: nvbuf_surface_ref_internal fails on attached (820) & pooled (830) */
    g_fail_surf_ref_at = 1;
    g_force_va_buf_vpp_ok = 1;
    (void)btc->transform(GST_BASE_TRANSFORM(el), ib, ob2);
    gst_buffer_unref(ob2);
    /* Succeed once to register a pooled surface, then fail ref on pooled lookup (830) */
    GstBuffer *ob3 = gst_buffer_new_allocate(NULL, 16 * 16 * 4, NULL);
    g_force_va_buf_vpp_ok = 1;
    assert(btc->transform(GST_BASE_TRANSFORM(el), ib, ob3) == GST_FLOW_OK);
    gst_buffer_unref(ob3); /* pooled surface now unique! */
    GstBuffer *ob4 = gst_buffer_new_allocate(NULL, 16 * 16 * 4, NULL);
    g_fail_surf_ref_at = 1;
    g_force_va_buf_vpp_ok = 1;
    (void)btc->transform(GST_BASE_TRANSFORM(el), ib, ob4);
    gst_buffer_unref(ob4);

    /* 9. finish_device_output DMABuf faults (703-704, 710-711, 718-719, 725-727, 731, 738-739) */
    int pfd[2];
    assert(pipe(pfd) == 0);
    g_fake_map_fd = pfd[0];
    assert(btc->set_caps(GST_BASE_TRANSFORM(el), raw_rgba, dma_rgba));
    GstBuffer *dmab = gst_buffer_new_allocate(NULL, 16 * 16 * 4, NULL);
    gst_buffer_add_video_meta(dmab, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_FORMAT_RGBA, 16, 16);

    g_fail_get_map_params = 1;
    g_force_va_buf_vpp_ok = 1;
    assert(btc->transform(GST_BASE_TRANSFORM(el), ib, dmab) == GST_FLOW_ERROR);

    g_fake_map_params = 1;
    g_bad_pitch_map_params = 1;
    g_force_va_buf_vpp_ok = 1;
    assert(btc->transform(GST_BASE_TRANSFORM(el), ib, dmab) == GST_FLOW_ERROR);
    g_bad_pitch_map_params = 0;

    g_fail_dup = 1;
    g_force_va_buf_vpp_ok = 1;
    assert(btc->transform(GST_BASE_TRANSFORM(el), ib, dmab) == GST_FLOW_ERROR);

    g_fail_dmabuf_alloc = 1;
    g_force_va_buf_vpp_ok = 1;
    assert(btc->transform(GST_BASE_TRANSFORM(el), ib, dmab) == GST_FLOW_ERROR);

    /* Existing GstVideoMeta removed (731) + add_video_meta_full fails (738-739), then succeeds
     * (741) */
    g_fail_add_video_meta = 1;
    g_force_va_buf_vpp_ok = 1;
    assert(btc->transform(GST_BASE_TRANSFORM(el), ib, dmab) == GST_FLOW_ERROR);
    GstBuffer *dmab2 = gst_buffer_new_allocate(NULL, 16 * 16 * 4, NULL);
    g_force_va_buf_vpp_ok = 1;
    assert(btc->transform(GST_BASE_TRANSFORM(el), ib, dmab2) == GST_FLOW_OK);
    gst_buffer_unref(dmab2);
    g_fake_map_params = 0;
    gst_buffer_unref(dmab);

    /* 10. transform_device faults (910, 919, 927-928) + copy_surface_to_raw faults (629, 636,
     *     646-647) */
    NvBufSurface *dev_in = NULL;
    assert(__real_NvBufSurfaceCreate(&dev_in, 1, &sp) == 0);
    dev_in->memType = NVBUF_MEM_CUDA_DEVICE;
    dev_in->numFilled = 0; /* triggers 910 */
    GstBuffer *din_buf = gst_buffer_new_allocate(NULL, 16 * 16 * 4, NULL);
    gst_nv_convert_attach_surface(din_buf, dev_in);
    assert(btc->set_caps(GST_BASE_TRANSFORM(el), nvmm_rgba, nvmm_rgba));
    assert(btc->transform(GST_BASE_TRANSFORM(el), din_buf, ob) == GST_FLOW_ERROR);

    dev_in->numFilled = 1;
    /* Invalid out colorFormat BGRA -> 919 */
    assert(btc->set_caps(GST_BASE_TRANSFORM(el), nvmm_rgba, nvmm_bgra));
    assert(btc->transform(GST_BASE_TRANSFORM(el), din_buf, ob) == GST_FLOW_ERROR);

    /* NvBufSurfaceCreate fails in transform_device -> 927-928 */
    assert(btc->set_caps(GST_BASE_TRANSFORM(el), nvmm_rgba, nvmm_rgba));
    GstElement *el2 = gst_element_factory_make("nvvideoconvert", NULL);
    assert(btc->set_caps(GST_BASE_TRANSFORM(el2), nvmm_rgba, nvmm_rgba));
    g_fail_surf_create_at = 1;
    assert(btc->transform(GST_BASE_TRANSFORM(el2), din_buf, ob) == GST_FLOW_ERROR);
    gst_object_unref(el2);

    /* copy_surface_to_raw faults (629, 636, 646-647): device -> raw_rgba */
    assert(btc->set_caps(GST_BASE_TRANSFORM(el), nvmm_rgba, raw_rgba));
    g_force_hip_surf_ok = 1;
    g_fail_sync_for_cpu = 1;
    assert(btc->transform(GST_BASE_TRANSFORM(el), din_buf, ob) == GST_FLOW_ERROR);
    g_force_hip_surf_ok = 1;
    g_corrupt_out_planes = 1;
    assert(btc->transform(GST_BASE_TRANSFORM(el), din_buf, ob) == GST_FLOW_ERROR);
    g_force_hip_surf_ok = 1;
    g_corrupt_out_planes = 2;
    assert(btc->transform(GST_BASE_TRANSFORM(el), din_buf, ob) == GST_FLOW_ERROR);
    g_corrupt_out_planes = 0;
    g_force_hip_surf_ok = 1;
    assert(btc->transform(GST_BASE_TRANSFORM(el), din_buf, ob) == GST_FLOW_OK);
    gst_buffer_unref(din_buf);

    /* 11. import_dmabuf faults: fd < 0 (1034), mem_size == 0 (1039), invalid colorFormat (1057),
     *     and import success (1146, 1178) */
    GstAllocator *dalloc = gst_dmabuf_allocator_new();
    GstBuffer *db_in = gst_buffer_new();
    gst_buffer_append_memory(db_in, gst_dmabuf_allocator_alloc(dalloc, dup(pfd[0]), 4096));
    assert(btc->set_caps(GST_BASE_TRANSFORM(el), dma_rgba, nvmm_rgba));
    g_fail_dmabuf_get_fd = 1;
    g_force_va_buf_vpp_ok = 1;
    (void)btc->transform(GST_BASE_TRANSFORM(el), db_in, ob);

    g_fake_surf_import_ok = 1;
    g_force_hip_surf_ok = 1;
    assert(btc->transform(GST_BASE_TRANSFORM(el), db_in, ob) == GST_FLOW_OK);
    g_fake_surf_import_ok = 0;

    GstBuffer *db_zero = gst_buffer_new();
    gst_buffer_append_memory(db_zero, gst_dmabuf_allocator_alloc(dalloc, dup(pfd[0]), 0));
    g_force_va_buf_vpp_ok = 1;
    (void)btc->transform(GST_BASE_TRANSFORM(el), db_zero, ob);
    gst_buffer_unref(db_zero);

    assert(btc->set_caps(GST_BASE_TRANSFORM(el), dma_bgra, nvmm_rgba));
    g_force_va_buf_vpp_ok = 1;
    (void)btc->transform(GST_BASE_TRANSFORM(el), db_in, ob);
    gst_buffer_unref(db_in);
    gst_object_unref(dalloc);

    /* 12. stage_device_batch faults (1084, 1093-1094, 1097-1098, 1162-1164) +
     *     va_locked + MAINSTREAM_545_HARDWARE (1186-1187) */
    NvBufSurface *sys_batch = NULL;
    assert(__real_NvBufSurfaceCreate(&sys_batch, 2, &sp) == 0);
    sys_batch->memType = NVBUF_MEM_SYSTEM;
    GstBuffer *sb_buf = gst_buffer_new_allocate(NULL, 16 * 16 * 4, NULL);
    gst_nv_convert_attach_surface(sb_buf, sys_batch);

    /* va_locked + sys_batch numFilled > batchSize -> 1084 AND 1162-1164! */
    assert(btc->set_caps(GST_BASE_TRANSFORM(el), va_nv12, nvmm_rgba));
    sys_batch->numFilled = 3;
    assert(btc->transform(GST_BASE_TRANSFORM(el), sb_buf, ob) == GST_FLOW_ERROR);

    /* stage_device_batch NvBufSurfaceCreate fails -> 1093-1094 */
    sys_batch->numFilled = 2;
    g_fail_surf_create_at = 1;
    assert(btc->transform(GST_BASE_TRANSFORM(el), sb_buf, ob) == GST_FLOW_ERROR);

    /* stage_device_batch NvBufSurfaceCopy fails -> 1097-1098, then succeeds (1100-1101, 1166, 1171)
     */
    g_fail_surf_copy = 1;
    assert(btc->transform(GST_BASE_TRANSFORM(el), sb_buf, ob) == GST_FLOW_ERROR);
    g_force_hip_surf_ok = 2;
    assert(btc->transform(GST_BASE_TRANSFORM(el), sb_buf, ob) == GST_FLOW_OK);

    /* va_locked + non-device single frame + MAINSTREAM_545_HARDWARE=1 -> 1186-1187! */
    sys_batch->numFilled = 1;
    g_setenv("MAINSTREAM_545_HARDWARE", "1", TRUE);
    assert(btc->transform(GST_BASE_TRANSFORM(el), sb_buf, ob) == GST_FLOW_ERROR);
    g_unsetenv("MAINSTREAM_545_HARDWARE");

    /* 13. transform_va_target with attached NV12 surface reused (gstnvvideoconvert.c:1018) */
    GstCaps *nvmm_nv12 = gst_caps_from_string(
        "video/x-raw(memory:NVMM), format=NV12, width=16, height=16, framerate=30/1");
    NvBufSurfaceCreateParams nv12_p = {0};
    nv12_p.width = 16;
    nv12_p.height = 16;
    nv12_p.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    nv12_p.layout = NVBUF_LAYOUT_PITCH;
    nv12_p.memType = NVBUF_MEM_SYSTEM;
    NvBufSurface *va_out_s = NULL;
    assert(__real_NvBufSurfaceCreate(&va_out_s, 1, &nv12_p) == 0);
    va_out_s->memType = NVBUF_MEM_CUDA_DEVICE;
    va_out_s->numFilled = 1;
    GstBuffer *va_in_buf = gst_buffer_new_allocate(NULL, 16 * 16 * 3 / 2, NULL);
    GstBuffer *va_out_buf = gst_buffer_new_allocate(NULL, 16 * 16 * 3 / 2, NULL);
    gst_nv_convert_attach_surface(va_out_buf, va_out_s);
    assert(btc->set_caps(GST_BASE_TRANSFORM(el), va_nv12, nvmm_nv12));
    g_force_va_to_surf_ok = 1;
    assert(btc->transform(GST_BASE_TRANSFORM(el), va_in_buf, va_out_buf) == GST_FLOW_OK);
    gst_buffer_unref(va_in_buf);
    gst_buffer_unref(va_out_buf);
    gst_caps_unref(nvmm_nv12);

    gst_buffer_unref(sb_buf);
    close(pfd[0]);
    close(pfd[1]);
    gst_buffer_unref(ib);
    gst_buffer_unref(ob);
    gst_caps_unref(drm_caps);
    gst_caps_unref(raw_rgba);
    gst_caps_unref(nvmm_rgba);
    gst_caps_unref(dma_rgba);
    gst_caps_unref(va_nv12);
    gst_caps_unref(raw_bgra);
    gst_caps_unref(nvmm_bgra);
    gst_caps_unref(dma_bgra);
    gst_object_unref(el);
    reset_hooks();
}

int main(int argc, char **argv)
{
    test_plugin_module();
    gst_init(&argc, &argv);
    assert(gst_nvvideoconvert_register(NULL));

    test_convert_c_edges();
#ifdef MAINSTREAM_TEST_HAVE_VA
    test_convert_vpp_faults();
#endif
    test_element_faults();

    printf("test_nvvideoconvert_faults: ALL PASS\n");
    return 0;
}
