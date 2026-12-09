/* SPDX-License-Identifier: Apache-2.0 */
#include "nvdsinfer_custom_impl.h"
#include <cstdlib>
#include <limits>

extern "C" bool ProfileFixture(const std::vector<NvDsInferLayerInfo> &layers,
                               const NvDsInferNetworkInfo &network,
                               const NvDsInferParseDetectionParams &parameters,
                               std::vector<NvDsInferObjectDetectionInfo> &objects)
{
    if (std::getenv("PROFILE_PARSER_FAIL") || layers.size() != 1 || network.width != 640 ||
        network.height != 640 || parameters.numClassesConfigured != 80 ||
        layers[0].inferDims.numDims != 2 || layers[0].inferDims.d[0] != 84 ||
        layers[0].inferDims.d[1] != 8400)
        return false;
    const auto *data = static_cast<const float *>(layers[0].buffer);
    for (unsigned i = 0; i < 20; ++i) {
        NvDsInferObjectDetectionInfo object{};
        object.classId = i;
        object.left = data[i] - data[2 * 8400 + i] / 2;
        object.top = data[8400 + i] - data[3 * 8400 + i] / 2;
        object.width = data[2 * 8400 + i];
        object.height = data[3 * 8400 + i];
        object.detectionConfidence = data[(4 + i) * 8400 + i];
        if (std::getenv("PROFILE_PARSER_CORRUPT"))
            object.classId = 79;
        if (std::getenv("PROFILE_PARSER_NONFINITE"))
            object.detectionConfidence = std::numeric_limits<float>::quiet_NaN();
        objects.push_back(object);
    }
    return true;
}
