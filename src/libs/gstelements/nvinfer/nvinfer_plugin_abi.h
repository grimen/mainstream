/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * DS 9.1 PluginFactory / InitializeInputLayers from
 * includes/nvdsinfer_custom_impl.h (read-only). That header includes
 * NvInfer.h (nvinfer1::IPluginFactory). This runtime is MIGraphX + HIP —
 * nvinfer does not include NvInfer.h or link TensorRT.
 *
 * Frozen symbols (extern "C", unmangled):
 *   NvDsInferPluginFactoryRuntimeGet
 *   NvDsInferPluginFactoryRuntimeDestroy
 *   NvDsInferInitializeInputLayers
 *
 * Get's TensorRT type is nvinfer1::IPluginFactory*&. A C++ reference-to-pointer
 * has the same call ABI as a pointer-to-pointer. The stand-in below is a HIP
 * plugin vtable; do not fake TensorRT classes. Optional NvDsInferHipPluginEnqueue
 * is used when Get is absent.
 *
 * Named MIGraphX experimental custom op registered by the custom-lib:
 *   nvinfer_iplugin
 */
#ifndef NVINFER_PLUGIN_ABI_H
#define NVINFER_PLUGIN_ABI_H

#include "nvdsinfer.h"

#include <stdint.h>

#ifdef __cplusplus
#include <vector>
#else
#include <stdbool.h>
#endif

#define NVINFER_HIP_PLUGIN_ABI 1
#define NVINFER_MIGRAPHX_CUSTOM_OP_NAME "nvinfer_iplugin"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct NvDsInferHipPlugin NvDsInferHipPlugin;
typedef struct NvDsInferHipPluginFactory NvDsInferHipPluginFactory;

struct NvDsInferHipPlugin {
    int abi;
    /* stream is hipStream_t or NULL. bufs are HIP device ptrs when device==1,
     * host when device==0. Return 0 on success. */
    int (*enqueue)(NvDsInferHipPlugin *self, void *stream, void *const *bufs, int nbufs, int device,
                   const int64_t *shape, int32_t ndim);
};

struct NvDsInferHipPluginFactory {
    int abi;
    NvDsInferHipPlugin *(*create)(NvDsInferHipPluginFactory *self, const char *name);
};

bool NvDsInferPluginFactoryRuntimeGet(NvDsInferHipPluginFactory **pluginFactory);
void NvDsInferPluginFactoryRuntimeDestroy(NvDsInferHipPluginFactory *pluginFactory);

typedef int (*NvDsInferHipPluginEnqueueFn)(void *stream, void *const *bufs, int nbufs, int device,
                                           const int64_t *shape, int32_t ndim);
int NvDsInferHipPluginEnqueue(void *stream, void *const *bufs, int nbufs, int device,
                              const int64_t *shape, int32_t ndim);

#ifdef __cplusplus
} /* extern "C" */

extern "C" bool
NvDsInferInitializeInputLayers(std::vector<NvDsInferLayerInfo> const &inputLayersInfo,
                               NvDsInferNetworkInfo const &networkInfo, unsigned int maxBatchSize);
#endif

#endif
