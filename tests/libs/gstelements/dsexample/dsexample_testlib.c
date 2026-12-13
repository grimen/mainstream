/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Custom library for the dsexample tests. It implements the public C callback
 * ABI (customlib.h) and lets a test choose each callback's documented return
 * value through the environment:
 *   DSX_INIT_FAIL=1         SetInitParams returns 0 (caps rejected)
 *   DSX_EVENT_REJECT=<name> HandleEvent returns 0 for that event type
 *   DSX_COMPAT_NULL=1       GetCompatibleCaps returns NULL (nothing compatible)
 *   DSX_PROCESS=drop|error  ProcessBuffer returns DROP or ERROR
 *   DSX_PROCESS=copy        ProcessBuffer pushes a copy itself and returns ASYNC
 *   DSX_PROCESS=shrink      ProcessBuffer truncates the frame in place
 */
#include "customlib.h"

#include <string.h>

typedef struct {
    GstBaseTransform *element;
} TestCtx;

void *CreateCustomAlgoCtx(NvDsCustomLibCreateParams *params)
{
    TestCtx *ctx = g_new0(TestCtx, 1);
    ctx->element = params->element;
    return ctx;
}

void DestroyCustomAlgoCtx(void *ctx)
{
    g_free(ctx);
}

int SetInitParams(void *ctx, NvDsCustomLibCreateParams *params)
{
    (void)ctx;
    (void)params;
    return g_getenv("DSX_INIT_FAIL") ? 0 : 1;
}

int HandleEvent(void *ctx, GstEvent *event)
{
    const char *reject = g_getenv("DSX_EVENT_REJECT");
    (void)ctx;
    return !(reject && strcmp(reject, GST_EVENT_TYPE_NAME(event)) == 0);
}

GstCaps *GetCompatibleCaps(void *ctx, GstPadDirection direction, GstCaps *in_caps,
                           GstCaps *other_caps)
{
    (void)ctx;
    (void)direction;
    (void)in_caps;
    if (g_getenv("DSX_COMPAT_NULL")) {
        gst_caps_unref(other_caps);
        return NULL;
    }
    return other_caps;
}

int ProcessBuffer(void *ctx, GstBuffer *buf)
{
    TestCtx *t = ctx;
    const char *mode = g_getenv("DSX_PROCESS");
    if (!mode)
        return NVDS_CUSTOM_BUFFER_OK;
    if (strcmp(mode, "drop") == 0)
        return NVDS_CUSTOM_BUFFER_DROP;
    if (strcmp(mode, "error") == 0)
        return NVDS_CUSTOM_BUFFER_ERROR;
    if (strcmp(mode, "copy") == 0) {
        GstBuffer *copy = gst_buffer_copy_deep(buf);
        return gst_pad_push(GST_BASE_TRANSFORM_SRC_PAD(t->element), copy) == GST_FLOW_OK
                   ? NVDS_CUSTOM_BUFFER_ASYNC
                   : NVDS_CUSTOM_BUFFER_ERROR;
    }
    if (strcmp(mode, "shrink") == 0)
        gst_buffer_set_size(buf, 16);
    return NVDS_CUSTOM_BUFFER_OK;
}
