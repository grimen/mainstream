/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "nvinfer_custom_parse_abi.h"

#include <atomic>
#include <cstdio>

extern "C" bool
NvDsInferParseOccupancyPerson(const std::vector<NvDsInferLayerInfo> &outputLayersInfo,
                              const NvDsInferNetworkInfo &networkInfo,
                              const NvDsInferParseDetectionParams &detectionParams,
                              std::vector<NvDsInferObjectDetectionInfo> &objectList)
{
    (void)outputLayersInfo;
    (void)networkInfo;
    (void)detectionParams;
    static std::atomic<unsigned> frame{0};
    const unsigned current = frame.fetch_add(1);
    std::fprintf(stderr, "OCCUPANCY_ANALYTICS_DETECTOR frame=%u\n", current);
    if (current >= 40)
        return true;

    NvDsInferObjectDetectionInfo person{};
    person.classId = 0;
    person.left = 930.0f;
    person.top = 500.0f + 18.0f * current;
    person.width = 100.0f;
    person.height = 100.0f;
    person.detectionConfidence = 0.95f;
    objectList.push_back(person);
    return true;
}

CHECK_CUSTOM_PARSE_FUNC_PROTOTYPE(NvDsInferParseOccupancyPerson);
