/* SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 mainstream contributors
 *
 * Link stubs for compiling gstnvinfer_{property,yaml}_parser.cpp without CUDA.
 * NvDsInferContext_ResetInitParams matches includes/nvdsinfer_context.h + the
 * documented defaults in src/utils/nvdsinfer/nvdsinfer_context_impl.cpp
 * (memset + FP32 / Unknown / kNCHW / batch 1 / scale 1 / Detector / pool 2 /
 * autoIncMem 1 / maxGPUMemPer 99). We cannot compile that TU on CPU (CUDA).
 * NvDsInferContext_SetDynamicProperty is compiled from the fork source
 * (nvdsinfer_dynamic_properties.cpp) — not stubbed.
 */
#include "cuda_runtime_api.h"
#include "nvdsinfer_context.h"

#include <cstdio>
#include <cstring>

#include <glib.h>

extern const int DEFAULT_REINFER_INTERVAL = G_MAXINT;

extern "C" {

int cudaGetDeviceCount(int *count)
{
    if (count)
        *count = 1;
    return cudaSuccess;
}

const char *cudaGetErrorName(cudaError_t error)
{
    (void)error;
    return "cudaSuccess";
}

cudaError_t cudaGetLastError(void)
{
    return cudaSuccess;
}

void NvDsInferContext_ResetInitParams(NvDsInferContextInitParams *initParams)
{
    if (initParams == nullptr) {
        fprintf(stderr, "Warning. NULL initParams passed to "
                        "NvDsInferContext_ResetInitParams()\n");
        return;
    }

    memset(initParams, 0, sizeof(*initParams));

    initParams->networkMode = NvDsInferNetworkMode_FP32;
    initParams->networkInputFormat = NvDsInferFormat_Unknown;
    initParams->uffInputOrder = NvDsInferTensorOrder_kNCHW;
    initParams->netInputOrder = NvDsInferTensorOrder_kNCHW;
    initParams->maxBatchSize = 1;
    initParams->networkScaleFactor = 1.0;
    initParams->networkType = NvDsInferNetworkType_Detector;
    initParams->outputBufferPoolSize = NVDSINFER_MIN_OUTPUT_BUFFERPOOL_SIZE;
    initParams->autoIncMem = 1;
    initParams->maxGPUMemPer = 99.0;
}

} /* extern "C" */
