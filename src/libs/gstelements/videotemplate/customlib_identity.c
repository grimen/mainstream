/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * GREEN in-tree identity custom-lib for nvdsvideotemplate / dsexample.
 * ProcessBuffer leaves the GstBuffer unchanged.
 */
#include "customlib.h"

#include <stdlib.h>
#include <string.h>

void *CreateCustomAlgoCtx(NvDsCustomLibCreateParams *params)
{
    (void)params;
    return g_malloc0(1);
}

void DestroyCustomAlgoCtx(void *ctx)
{
    g_free(ctx);
}

int SetProperty(void *ctx, const char *key, const char *value)
{
    (void)ctx;
    (void)key;
    (void)value;
    return 1;
}

int SetInitParams(void *ctx, NvDsCustomLibCreateParams *params)
{
    (void)ctx;
    return params && params->in_caps && params->out_caps;
}

int HandleEvent(void *ctx, GstEvent *event)
{
    (void)ctx;
    (void)event;
    return 1;
}

GstCaps *GetCompatibleCaps(void *ctx, GstPadDirection direction, GstCaps *in_caps,
                           GstCaps *other_caps)
{
    (void)ctx;
    (void)direction;
    (void)in_caps;
    return gst_caps_ref(other_caps);
}

int ProcessBuffer(void *ctx, GstBuffer *inbuf)
{
    (void)ctx;
    (void)inbuf;
    return NVDS_CUSTOM_BUFFER_OK;
}

char *QueryProperties(void *ctx)
{
    (void)ctx;
    return g_strdup("hip-fill");
}
