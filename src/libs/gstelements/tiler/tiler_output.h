/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Compose-path selection and the reusable device output surfaces of
 * nvmultistreamtiler. Host-only logic: the HIP work is in tiler_hip.cu.
 */
#ifndef GST_NV_TILER_OUTPUT_H
#define GST_NV_TILER_OUTPUT_H

#include <gst/gst.h>
#include "nvbufsurface.h"

G_BEGIN_DECLS

typedef enum {
    /* Host blit into the mapped output frame. */
    GST_NV_TILER_PATH_HOST,
    /* Device compose; a failure falls back to the host blit. */
    GST_NV_TILER_PATH_DEVICE,
    /* Device compose; a failure is a flow error (compute-hw=1). */
    GST_NV_TILER_PATH_DEVICE_ONLY,
} GstNvTilerPath;

/* compute-hw: 0 auto, 1 GPU, 2 VIC. nvbuf-memory-type follows the element
 * enum (0 default, 1 pinned, 2 device, 3 unified, 4 surface array). Only a
 * CUDA_DEVICE input batch can be composed on the device. */
GstNvTilerPath gst_nv_tiler_select_path(guint compute_hw, gint nvbuf_memory_type,
                                        const NvBufSurface *in_s);

/* TRUE when a device surface is host memory (MAINSTREAM_CPU_NVMM_ALIAS). */
gboolean gst_nv_tiler_is_host_alias(NvBufSurface *s);

/* Create parameters of a one-slot output surface: linear HIP device memory
 * (never a VA image) so the compose kernel and a host download use it directly. */
gboolean gst_nv_tiler_output_params(NvBufSurfaceColorFormat fmt, guint width, guint height,
                                    guint gpu_id, NvBufSurfaceCreateParams *out);

#define GST_NV_TILER_POOL_MAX 8

/* Output surfaces kept across frames. The pool holds one reference on each;
 * a surface whose only reference is the pool's is free for the next frame. */
typedef struct {
    NvBufSurface *slot[GST_NV_TILER_POOL_MAX];
    guint n;
} GstNvTilerSurfacePool;

/* A one-slot surface matching p, with one reference owned by the caller
 * (release it with NvBufSurfaceDestroy). A free pooled surface is reused;
 * a free surface that no longer matches is dropped. When every pooled
 * surface is in use and the pool is full, the new surface is not pooled.
 * NULL when no surface can be created. */
NvBufSurface *gst_nv_tiler_pool_acquire(GstNvTilerSurfacePool *pool,
                                        const NvBufSurfaceCreateParams *p);

/* Drops the pool's references. Surfaces still held downstream stay alive
 * until their last holder releases them. */
void gst_nv_tiler_pool_clear(GstNvTilerSurfacePool *pool);

G_END_DECLS

#endif
