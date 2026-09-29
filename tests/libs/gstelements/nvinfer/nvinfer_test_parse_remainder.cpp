/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Fixture segmentation and instance-mask parsers. Frozen prototypes via
 * nvinfer_custom_parse_abi.h (no TensorRT). Records the layer the caller
 * presented so a test can prove NHWC was transposed to NCHW.
 */
#include "nvinfer_custom_parse_abi.h"

#include <cstdlib>
#include <cstring>

extern "C" int seg_seen_ndims;
extern "C" unsigned seg_seen_d0, seg_seen_d1, seg_seen_d2;
extern "C" float seg_seen_b1;
extern "C" float seg_seen_threshold;

int seg_seen_ndims;
unsigned seg_seen_d0, seg_seen_d1, seg_seen_d2;
float seg_seen_b1;
float seg_seen_threshold;

extern "C" bool NvDsInferParseSemSegRemainder(
    std::vector<NvDsInferLayerInfo> const &outputLayersInfo,
    NvDsInferNetworkInfo const &networkInfo, float segmentationThreshold, unsigned int numClasses,
    int *classificationMap, float *&classProbabilityMap)
{
    (void)numClasses;
    seg_seen_threshold = segmentationThreshold;
    seg_seen_ndims = 0;
    seg_seen_d0 = seg_seen_d1 = seg_seen_d2 = 0;
    seg_seen_b1 = -1.f;
    if (!outputLayersInfo.empty()) {
        const NvDsInferLayerInfo &info = outputLayersInfo[0];
        seg_seen_ndims = (int)info.inferDims.numDims;
        if (info.inferDims.numDims > 0)
            seg_seen_d0 = info.inferDims.d[0];
        if (info.inferDims.numDims > 1)
            seg_seen_d1 = info.inferDims.d[1];
        if (info.inferDims.numDims > 2)
            seg_seen_d2 = info.inferDims.d[2];
        if (info.buffer)
            seg_seen_b1 = static_cast<const float *>(info.buffer)[1];
    }
    if (classificationMap && networkInfo.width > 0 && networkInfo.height > 0) {
        size_t n = (size_t)networkInfo.width * (size_t)networkInfo.height;
        classificationMap[0] = 7;
        classificationMap[n - 1] = 3;
    }
    if (classProbabilityMap)
        classProbabilityMap[0] = segmentationThreshold;
    return true;
}

CHECK_CUSTOM_SEM_SEGMENTATION_PARSE_FUNC_PROTOTYPE(NvDsInferParseSemSegRemainder)

extern "C" bool NvDsInferParseMaskRemainder(
    std::vector<NvDsInferLayerInfo> const &outputLayersInfo,
    NvDsInferNetworkInfo const &networkInfo, NvDsInferParseDetectionParams const &detectionParams,
    std::vector<NvDsInferInstanceMaskInfo> &objectList)
{
    NvDsInferInstanceMaskInfo obj;
    (void)outputLayersInfo;
    (void)networkInfo;
    (void)detectionParams;
    memset(&obj, 0, sizeof obj);
    obj.classId = 1;
    obj.detectionConfidence = 0.8f;
    obj.left = 1.f;
    obj.top = 2.f;
    obj.width = 3.f;
    obj.height = 4.f;
    obj.mask_width = 2;
    obj.mask_height = 1;
    obj.mask_size = 2 * sizeof(float);
    obj.mask = static_cast<float *>(std::malloc(obj.mask_size));
    if (!obj.mask)
        return false;
    obj.mask[0] = 0.2f;
    obj.mask[1] = 0.9f;
    objectList.push_back(obj);
    return true;
}

CHECK_CUSTOM_INSTANCE_MASK_PARSE_FUNC_PROTOTYPE(NvDsInferParseMaskRemainder)
