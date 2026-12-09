/* SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 mainstream contributors
 * Float semantic-segmentation parser for the open TAO fixture.
 * The custom-parser bridge presents float tensors, so the INT64 SegFormer
 * parser cannot read this output. Coverage is the fraction of class-1 pixels
 * in the attached class map: a 2x2 checker [1, 0, 0, 1] is exactly 0.5.
 */
#include "nvdsinfer.h"

#include <algorithm>
#include <cstdint>
#include <vector>

extern "C" bool NvDsInferParseCustomSegOpen(std::vector<NvDsInferLayerInfo> const &outputLayersInfo,
                                            NvDsInferNetworkInfo const &networkInfo,
                                            float segmentationThreshold, unsigned int numClasses,
                                            int *classificationMap, float *&classProbabilityMap)
{
    const float *samples = nullptr;
    unsigned layer_h = 0;
    unsigned layer_w = 0;
    (void)numClasses;
    (void)classProbabilityMap;
    if (!classificationMap || networkInfo.width == 0 || networkInfo.height == 0)
        return false;
    for (const auto &layer : outputLayersInfo) {
        if (layer.isInput || !layer.buffer)
            continue;
        samples = static_cast<const float *>(layer.buffer);
        if (layer.inferDims.numDims >= 3) {
            layer_h = layer.inferDims.d[1];
            layer_w = layer.inferDims.d[2];
        }
        else if (layer.inferDims.numDims == 2) {
            layer_h = layer.inferDims.d[0];
            layer_w = layer.inferDims.d[1];
        }
        break;
    }
    if (!samples || layer_h == 0 || layer_w == 0)
        return false;
    const float threshold = segmentationThreshold;
    for (unsigned y = 0; y < networkInfo.height; y++) {
        const unsigned sy = std::min(layer_h - 1, y * layer_h / networkInfo.height);
        for (unsigned x = 0; x < networkInfo.width; x++) {
            const unsigned sx = std::min(layer_w - 1, x * layer_w / networkInfo.width);
            const float value = samples[sy * layer_w + sx];
            classificationMap[y * networkInfo.width + x] = value >= threshold ? 1 : 0;
        }
    }
    return true;
}
