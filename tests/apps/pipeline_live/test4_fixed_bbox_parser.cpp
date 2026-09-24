/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * deepstream-test4 harness detector (#377): a DS custom bbox parser
 * (NvDsInferParseCustomFunc, loaded by nvinfer via custom-lib-path +
 * parse-bbox-func-name) that reports one class-0 box per frame. It stands in
 * for resnet18_trafficcamnet on a box with no weights. The prototype comes from
 * nvinfer_custom_parse_abi.h because includes/nvdsinfer_custom_impl.h pulls
 * in TensorRT headers.
 *
 * Keep the numbers in step with BOX_* in run_deepstream_test4_host.sh.
 */
#include "nvinfer_custom_parse_abi.h"

extern "C" bool NvDsInferParseTest4FixedBox(std::vector<NvDsInferLayerInfo> const &outputLayersInfo,
                                            NvDsInferNetworkInfo const &networkInfo,
                                            NvDsInferParseDetectionParams const &detectionParams,
                                            std::vector<NvDsInferObjectDetectionInfo> &objectList)
{
    (void)outputLayersInfo;
    (void)networkInfo;
    (void)detectionParams;
    NvDsInferObjectDetectionInfo o{};
    o.classId = 0; /* deepstream-test4 PGIE_CLASS_ID_VEHICLE */
    o.left = 64.0f;
    o.top = 48.0f;
    o.width = 128.0f;
    o.height = 96.0f;
    o.detectionConfidence = 0.9f;
    objectList.push_back(o);
    return true;
}

CHECK_CUSTOM_PARSE_FUNC_PROTOTYPE(NvDsInferParseTest4FixedBox);
