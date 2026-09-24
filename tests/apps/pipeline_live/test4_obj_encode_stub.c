/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Link stub for the nvds_obj_encode API (frozen includes/nvds_obj_encode.h)
 * that unmodified deepstream-test4 calls from its nvinfer src-pad probe.
 * The runtime has no nvds_obj_encode / libnvds_batch_jpegenc yet (#377
 * follow-up). With msg2p-newapi=0 the app never reads the encoder's output, so
 * a context that accepts work and attaches nothing does not change what the
 * app publishes. create_context must be non-NULL or the app exits
 * ("Unable to create context").
 */
#include <stdbool.h>

#include "nvbufsurface.h"
#include "nvdsmeta.h"
#include "nvds_obj_encode.h"

struct _NvDsObjEncCtx {
    int gpu_id;
};

static struct _NvDsObjEncCtx g_ctx;

NvDsObjEncCtxHandle nvds_obj_enc_create_context(int gpu_id)
{
    g_ctx.gpu_id = gpu_id;
    return &g_ctx;
}

bool nvds_obj_enc_process(NvDsObjEncCtxHandle ctx, NvDsObjEncUsrArgs *args, NvBufSurface *surf,
                          NvDsObjectMeta *obj, NvDsFrameMeta *frame)
{
    (void)args;
    (void)surf;
    (void)obj;
    (void)frame;
    return ctx != NULL;
}

void nvds_obj_enc_finish(NvDsObjEncCtxHandle ctx)
{
    (void)ctx;
}

void nvds_obj_enc_destroy_context(NvDsObjEncCtxHandle ctx)
{
    (void)ctx;
}
