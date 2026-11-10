/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Deterministic detector for the shipped analytics sample configuration:
 * one class-0 vehicle crosses stream-0's Exit line at x~970, while four
 * class-2 people inside stream-1's OC polygon disappear after the two-second
 * overcrowding threshold. Coordinates match the 1920x1080 mux output.
 */
#include "nvinfer_custom_parse_abi.h"

#include <atomic>

extern "C" bool
NvDsInferParseAnalyticsHostBoxes(const std::vector<NvDsInferLayerInfo> &outputLayersInfo,
                                 const NvDsInferNetworkInfo &networkInfo,
                                 const NvDsInferParseDetectionParams &detectionParams,
                                 std::vector<NvDsInferObjectDetectionInfo> &objectList)
{
    (void)outputLayersInfo;
    (void)networkInfo;
    (void)detectionParams;
    static std::atomic<unsigned> calls{0};
    const unsigned frame = calls.fetch_add(1) / 2; /* two sources per batch */

    NvDsInferObjectDetectionInfo vehicle{};
    vehicle.classId = 0;
    vehicle.left = 930.0f;
    vehicle.top = 500.0f + 18.0f * (frame < 20 ? frame : 20);
    vehicle.width = 80.0f;
    vehicle.height = 160.0f;
    vehicle.detectionConfidence = 0.95f;
    objectList.push_back(vehicle);

    if (frame < 65) {
        for (unsigned i = 0; i < 4; ++i) {
            NvDsInferObjectDetectionInfo person{};
            person.classId = 2;
            person.left = 230.0f + 80.0f * i;
            person.top = 700.0f;
            person.width = 56.0f;
            person.height = 72.0f;
            person.detectionConfidence = 0.9f;
            objectList.push_back(person);
        }
    }
    return true;
}

CHECK_CUSTOM_PARSE_FUNC_PROTOTYPE(NvDsInferParseAnalyticsHostBoxes);
