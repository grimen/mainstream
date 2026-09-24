/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * deepstream-test3 harness detector (#282): a DS custom bbox parser
 * (NvDsInferParseCustomFunc, loaded by nvinfer via custom-lib-path +
 * parse-bbox-func-name) that reports one PGIE_CLASS_ID_VEHICLE (0) and one
 * PGIE_CLASS_ID_PERSON (2) box per frame, standing in for
 * resnet18_trafficcamnet on a box with no weights. With batch-size = N the
 * parser runs once per frame of the batch, so every frame of every source
 * must carry exactly one vehicle and one person.
 *
 * The prototype comes from nvinfer_custom_parse_abi.h because
 * includes/nvdsinfer_custom_impl.h pulls in TensorRT headers. Keep the class
 * ids in step with test_test3_multiuri.c.
 */
#include "nvinfer_custom_parse_abi.h"

extern "C" bool
NvDsInferParseTest3FixedBoxes(std::vector<NvDsInferLayerInfo> const &outputLayersInfo,
                              NvDsInferNetworkInfo const &networkInfo,
                              NvDsInferParseDetectionParams const &detectionParams,
                              std::vector<NvDsInferObjectDetectionInfo> &objectList)
{
    (void)outputLayersInfo;
    (void)networkInfo;
    (void)detectionParams;
    NvDsInferObjectDetectionInfo vehicle{};
    vehicle.classId = 0;
    vehicle.left = 32.0f;
    vehicle.top = 24.0f;
    vehicle.width = 96.0f;
    vehicle.height = 64.0f;
    vehicle.detectionConfidence = 0.9f;
    objectList.push_back(vehicle);

    NvDsInferObjectDetectionInfo person{};
    person.classId = 2;
    person.left = 160.0f;
    person.top = 40.0f;
    person.width = 48.0f;
    person.height = 120.0f;
    person.detectionConfidence = 0.8f;
    objectList.push_back(person);
    return true;
}

CHECK_CUSTOM_PARSE_FUNC_PROTOTYPE(NvDsInferParseTest3FixedBoxes);
