/* SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 mainstream contributors
 * Instance-mask parser for the open TAO fixture.
 * The mask tensor is four floats [1, 0, 0, 1]. Coverage is the fraction of
 * samples >= segmentation-threshold (0.5), which is 2/4 = 0.5. The box is
 * attached so the engine has an object to hang the mask on; the instance
 * oracle reads the mask, not the box.
 */
#include "nvdsinfer.h"

#include <cstdlib>
#include <cstring>
#include <vector>

/* nvdsinfer_custom_impl.h pulls NvInfer.h, which this host does not ship.
 * The parameter is unused. The typedef matches that header so the extern "C"
 * symbol has the same reference argument. */
typedef struct {
    unsigned int numClassesConfigured;
    std::vector<float> perClassPreclusterThreshold;
    std::vector<float> perClassPostclusterThreshold;
    std::vector<float> &perClassThreshold = perClassPreclusterThreshold;
} NvDsInferParseDetectionParams;

extern "C" bool
NvDsInferParseCustomInstanceOpen(std::vector<NvDsInferLayerInfo> const &outputLayersInfo,
                                 NvDsInferNetworkInfo const &networkInfo,
                                 NvDsInferParseDetectionParams const &detectionParams,
                                 std::vector<NvDsInferInstanceMaskInfo> &objectList)
{
    const float *samples = nullptr;
    (void)networkInfo;
    (void)detectionParams;
    for (const auto &layer : outputLayersInfo) {
        if (!layer.isInput && layer.buffer) {
            samples = static_cast<const float *>(layer.buffer);
            break;
        }
    }
    if (!samples)
        return false;
    float *mask = static_cast<float *>(std::malloc(4 * sizeof(float)));
    if (!mask)
        return false;
    std::memcpy(mask, samples, 4 * sizeof(float));
    NvDsInferInstanceMaskInfo info{};
    info.classId = 0;
    info.left = 10.f;
    info.top = 20.f;
    info.width = 20.f;
    info.height = 20.f;
    info.detectionConfidence = 0.95f;
    info.mask = mask;
    info.mask_width = 2;
    info.mask_height = 2;
    info.mask_size = 4 * sizeof(float);
    objectList.push_back(info);
    return true;
}
