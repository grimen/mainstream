/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Standalone enqueue is permitted only when PluginFactoryRuntimeGet is absent. */
#include "nvinfer_plugin_abi.h"

static int hits;

int NvDsInferHipPluginEnqueue(void *stream, void *const *bufs, int nbufs, int device,
                              const int64_t *shape, int32_t ndim)
{
    (void)stream;
    if (!bufs || nbufs != 1 || !bufs[0] || device || !shape || ndim != 1 || shape[0] != 2)
        return -1;
    float *values = (float *)bufs[0];
    values[0] *= 2.f;
    values[1] *= 2.f;
    hits++;
    return 0;
}

int nvinfer_test_standalone_hits(void)
{
    return hits;
}
