/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "mux_hip.h"
#include "mux_blit.h"

NvBufSurface *gst_nv_mux_buffer_device_surface(GstBuffer *buf)
{
    NvBufSurface *s = gst_nv_buffer_peek_surface(buf);
    if (s && s->memType == NVBUF_MEM_CUDA_DEVICE)
        return s;
    return NULL;
}

#ifndef MAINSTREAM_HAVE_HIP
gboolean gst_nv_mux_hip_available(void)
{
    return FALSE;
}

guint64 gst_nv_mux_hip_h2d_count(void)
{
    return 0;
}

guint64 gst_nv_mux_hip_d2h_count(void)
{
    return 0;
}

guint64 gst_nv_mux_hip_compose_gpu0_count(void)
{
    return 0;
}

guint64 gst_nv_mux_hip_batch_sync_count(void)
{
    return 0;
}

gboolean gst_nv_mux_hip_compose_frame(GstBuffer *in, const GstVideoInfo *in_info, NvBufSurface *dst,
                                      guint index, gboolean enable_padding,
                                      guint interpolation_method)
{
    (void)in;
    (void)in_info;
    (void)dst;
    (void)index;
    (void)enable_padding;
    (void)interpolation_method;
    return FALSE;
}

gboolean gst_nv_mux_hip_compose_frame_async(GstBuffer *in, const GstVideoInfo *in_info,
                                            NvBufSurface *dst, guint index,
                                            gboolean enable_padding, guint interpolation_method)
{
    return gst_nv_mux_hip_compose_frame(in, in_info, dst, index, enable_padding,
                                        interpolation_method);
}

gboolean gst_nv_mux_hip_synchronize(NvBufSurface *dst)
{
    (void)dst;
    return FALSE;
}
#endif
