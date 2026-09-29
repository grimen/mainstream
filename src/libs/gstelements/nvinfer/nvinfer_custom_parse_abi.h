/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * DS 9.1 NvDsInferParseCustomFunc ABI from includes/nvdsinfer_custom_impl.h
 * (read-only). That header also includes TensorRT (NvInfer.h); nvinfer does
 * not. Layout must stay compatible with the frozen prototype. The C++ struct
 * is not inside extern "C" (C++ members); the function has C linkage like DS.
 */
#ifndef NVINFER_CUSTOM_PARSE_ABI_H
#define NVINFER_CUSTOM_PARSE_ABI_H

#include "nvdsinfer.h"

#include <vector>
#include <string>

#ifdef __cplusplus

struct NvDsInferParseDetectionParams {
    unsigned int numClassesConfigured;
    std::vector<float> perClassPreclusterThreshold;
    std::vector<float> perClassPostclusterThreshold;
    std::vector<float> &perClassThreshold = perClassPreclusterThreshold;
};

extern "C" {

typedef bool (*NvDsInferParseCustomFunc)(std::vector<NvDsInferLayerInfo> const &outputLayersInfo,
                                         NvDsInferNetworkInfo const &networkInfo,
                                         NvDsInferParseDetectionParams const &detectionParams,
                                         std::vector<NvDsInferObjectDetectionInfo> &objectList);

typedef bool (*NvDsInferClassiferParseCustomFunc)(
    std::vector<NvDsInferLayerInfo> const &outputLayersInfo,
    NvDsInferNetworkInfo const &networkInfo, float classifierThreshold,
    std::vector<NvDsInferAttribute> &attrList, std::string &descString);

/* Frozen includes/nvdsinfer_custom_impl.h prototypes, without NvInfer.h. */
typedef bool (*NvDsInferInstanceMaskParseCustomFunc)(
    std::vector<NvDsInferLayerInfo> const &outputLayersInfo,
    NvDsInferNetworkInfo const &networkInfo, NvDsInferParseDetectionParams const &detectionParams,
    std::vector<NvDsInferInstanceMaskInfo> &objectList);

typedef bool (*NvDsInferSemSegmentationParseCustomFunc)(
    std::vector<NvDsInferLayerInfo> const &outputLayersInfo,
    NvDsInferNetworkInfo const &networkInfo, float segmentationThreshold, unsigned int numClasses,
    int *classificationMap, float *&classProbabilityMap);

#define CHECK_CUSTOM_INSTANCE_MASK_PARSE_FUNC_PROTOTYPE(customParseFunc)                           \
    static void __attribute__((unused)) checkFunc_##customParseFunc(                               \
        NvDsInferInstanceMaskParseCustomFunc func = customParseFunc)                               \
    {                                                                                              \
        (void)func;                                                                                \
    }                                                                                              \
    extern "C" bool customParseFunc(std::vector<NvDsInferLayerInfo> const &outputLayersInfo,       \
                                    NvDsInferNetworkInfo const &networkInfo,                       \
                                    NvDsInferParseDetectionParams const &detectionParams,          \
                                    std::vector<NvDsInferInstanceMaskInfo> &objectList);

#define CHECK_CUSTOM_SEM_SEGMENTATION_PARSE_FUNC_PROTOTYPE(customParseFunc)                        \
    static void __attribute__((unused)) checkFunc_##customParseFunc(                               \
        NvDsInferSemSegmentationParseCustomFunc func = customParseFunc)                            \
    {                                                                                              \
        (void)func;                                                                                \
    }                                                                                              \
    extern "C" bool customParseFunc(std::vector<NvDsInferLayerInfo> const &outputLayersInfo,       \
                                    NvDsInferNetworkInfo const &networkInfo,                       \
                                    float segmentationThreshold, unsigned int numClasses,          \
                                    int *classificationMap, float *&classProbabilityMap);

#define CHECK_CUSTOM_PARSE_FUNC_PROTOTYPE(customParseFunc)                                         \
    static void __attribute__((unused)) checkFunc_##customParseFunc(                               \
        NvDsInferParseCustomFunc func = customParseFunc)                                           \
    {                                                                                              \
        (void)func;                                                                                \
    }                                                                                              \
    extern "C" bool customParseFunc(std::vector<NvDsInferLayerInfo> const &outputLayersInfo,       \
                                    NvDsInferNetworkInfo const &networkInfo,                       \
                                    NvDsInferParseDetectionParams const &detectionParams,          \
                                    std::vector<NvDsInferObjectDetectionInfo> &objectList);

} /* extern "C" */

#endif /* __cplusplus */

#endif
