// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
/* Clean-room axis estimator for the public mainstream customlib C ABI. */
#include "axis_math.h"
#include "customlib.h"
#include "gstnvdsmeta.h"
#include "nvbufsurface.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef CAN_ORIENTATION_HAVE_HIP
#define __HIP_PLATFORM_AMD__ 1
#include <hip/hip_runtime_api.h>
#endif

typedef struct {
    float rotation;
} CanResultMeta;

enum { CAN_RESULT_META = NVDS_GST_CUSTOM_META + 100 };

static void release_result(gpointer data, gpointer user_data)
{
    (void)user_data;
    NvDsUserMeta *meta = data;
    g_free(meta->user_meta_data);
    meta->user_meta_data = NULL;
}

void *CreateCustomAlgoCtx(NvDsCustomLibCreateParams *params)
{
    if (!params || !params->element)
        return NULL;
    return g_malloc0(1);
}

void DestroyCustomAlgoCtx(void *ctx)
{
    g_free(ctx);
}

int SetProperty(void *ctx, const char *key, const char *value)
{
    (void)ctx;
    return key && value && g_strcmp0(key, "config-file") == 0;
}

int SetInitParams(void *ctx, NvDsCustomLibCreateParams *params)
{
    return ctx && params && params->in_caps && params->out_caps;
}

int HandleEvent(void *ctx, GstEvent *event)
{
    return ctx && event;
}

GstCaps *GetCompatibleCaps(void *ctx, GstPadDirection direction, GstCaps *in_caps,
                           GstCaps *other_caps)
{
    (void)direction;
    (void)in_caps;
    if (!ctx && other_caps) {
        gst_caps_unref(other_caps);
        return NULL;
    }
    return other_caps;
}

/* Device surfaces reject NvBufSurfaceMap. Copy luma with HIP instead of
 * failing the buffer, which would stop the unmodified app before EOS. */
static int read_luma(NvBufSurface *surface, unsigned index, uint8_t **owned, const uint8_t **luma,
                     unsigned *width, unsigned *height, unsigned *pitch)
{
    NvBufSurfaceParams *sp = &surface->surfaceList[index];
    *owned = NULL;
    *width = sp->width;
    *height = sp->planeParams.height[0] ? sp->planeParams.height[0] : sp->height;
    *pitch = sp->planeParams.pitch[0] ? sp->planeParams.pitch[0] : sp->pitch;
    if (NvBufSurfaceMap(surface, index, 0, NVBUF_MAP_READ) == 0) {
        if (NvBufSurfaceSyncForCpu(surface, index, 0) != 0) {
            NvBufSurfaceUnMap(surface, index, 0);
            return -1;
        }
        *luma = sp->mappedAddr.addr[0];
        return 0;
    }
#ifdef CAN_ORIENTATION_HAVE_HIP
    if (surface->memType == NVBUF_MEM_CUDA_DEVICE && sp->dataPtr && *pitch && *height) {
        int previous = 0;
        size_t bytes = (size_t)(*pitch) * *height;
        uint8_t *host = malloc(bytes);
        if (!host)
            return -1;
        if (hipGetDevice(&previous) != hipSuccess ||
            hipSetDevice((int)surface->gpuId) != hipSuccess ||
            hipMemcpy(host, (uint8_t *)sp->dataPtr + sp->planeParams.offset[0], bytes,
                      hipMemcpyDeviceToHost) != hipSuccess) {
            free(host);
            return -1;
        }
        if (previous != (int)surface->gpuId)
            (void)hipSetDevice(previous);
        *owned = host;
        *luma = host;
        return 0;
    }
#else
    (void)surface;
#endif
    return -1;
}

int ProcessBuffer(void *ctx, GstBuffer *buffer)
{
    if (!ctx || !buffer)
        return NVDS_CUSTOM_BUFFER_ERROR;
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buffer);
    NvBufSurface *surface = gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(buffer),
                                                      g_quark_from_static_string("nvbufsurface"));
    if (!batch || !surface) {
        fprintf(stderr, "CAN_ORIENTATION_CUSTOM: missing %s\n", !batch ? "batch-meta" : "nvbufsurface");
        return NVDS_CUSTOM_BUFFER_ERROR;
    }
    for (NvDsMetaList *it = batch->frame_meta_list; it; it = it->next) {
        NvDsFrameMeta *frame = it->data;
        unsigned index = frame->batch_id;
        uint8_t *owned = NULL;
        const uint8_t *luma = NULL;
        unsigned width = 0, height = 0, pitch = 0;
        if (index >= surface->numFilled ||
            read_luma(surface, index, &owned, &luma, &width, &height, &pitch) != 0) {
            fprintf(stderr, "CAN_ORIENTATION_CUSTOM: luma read failed index=%u filled=%u memType=%d\n",
                    index, surface->numFilled, (int)surface->memType);
            return NVDS_CUSTOM_BUFFER_ERROR;
        }
        double angle = axis_orientation_deg(luma, width, height, pitch);
        free(owned);
        if (!owned)
            NvBufSurfaceUnMap(surface, index, 0);
        if (!isfinite(angle)) {
            fprintf(stderr, "CAN_ORIENTATION_CUSTOM: non-finite angle %ux%u pitch=%u\n", width, height,
                    pitch);
            return NVDS_CUSTOM_BUFFER_ERROR;
        }
        NvDsUserMeta *user = nvds_acquire_user_meta_from_pool(batch);
        if (!user)
            return NVDS_CUSTOM_BUFFER_ERROR;
        CanResultMeta *result = g_new(CanResultMeta, 1);
        result->rotation = (float)angle;
        user->user_meta_data = result;
        user->base_meta.meta_type = (NvDsMetaType)CAN_RESULT_META;
        user->base_meta.release_func = release_result;
        nvds_add_user_meta_to_frame(frame, user);
    }
    return NVDS_CUSTOM_BUFFER_OK;
}

char *QueryProperties(void *ctx)
{
    (void)ctx;
    return g_strdup("config-file:ignored; estimator:dark-axis-degrees");
}
