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
