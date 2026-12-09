// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
// NvDsInferParseCustomYoloV4 for the unmodified parallel-infer app.
// One detections tuple is left, top, width, height, score, class in network
// pixels. An empty layer list returns no objects: a dummy engine cannot invent a box.

#include "nvdsinfer_custom_impl.h"

#include <cstring>
#include <vector>

extern "C" bool NvDsInferParseCustomYoloV4(std::vector<NvDsInferLayerInfo> const &outputLayersInfo,
                                           NvDsInferNetworkInfo const &networkInfo,
                                           NvDsInferParseDetectionParams const &detectionParams,
                                           std::vector<NvDsInferObjectDetectionInfo> &objectList)
{
    (void)networkInfo;
    (void)detectionParams;
    objectList.clear();
    for (const NvDsInferLayerInfo &layer : outputLayersInfo) {
        if (!layer.buffer || layer.inferDims.numElements != 6 || layer.dataType != FLOAT)
            continue;
        const float *value = static_cast<const float *>(layer.buffer);
        if (!(value[4] > 0.4f) || !(value[2] > 0.f) || !(value[3] > 0.f))
            continue;
        NvDsInferObjectDetectionInfo object{};
        object.classId = static_cast<unsigned int>(value[5]);
        object.detectionConfidence = value[4];
        object.left = value[0];
        object.top = value[1];
        object.width = value[2];
        object.height = value[3];
        objectList.push_back(object);
        return true;
    }
    return true;
}

CHECK_CUSTOM_PARSE_FUNC_PROTOTYPE(NvDsInferParseCustomYoloV4);
