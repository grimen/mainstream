/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* C-ABI test module: either omits CreateCustomAlgoCtx (when NO_CREATE defined)
 * or returns NULL from CreateCustomAlgoCtx. */
#include "customlib.h"

#ifndef NO_CREATE
void *CreateCustomAlgoCtx(NvDsCustomLibCreateParams *params)
{
    (void)params;
    return NULL;
}
#endif

void DestroyCustomAlgoCtx(void *ctx)
{
    (void)ctx;
}

int ProcessBuffer(void *ctx, GstBuffer *inbuf)
{
    (void)ctx;
    (void)inbuf;
    return NVDS_CUSTOM_BUFFER_OK;
}
