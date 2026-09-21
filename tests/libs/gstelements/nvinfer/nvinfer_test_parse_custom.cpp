/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Fixture custom bbox parser .so. Frozen prototype NvDsInferParseCustomFunc
 * (includes/nvdsinfer_custom_impl.h) via nvinfer_custom_parse_abi.h — no
 * TensorRT. Returns one known bbox regardless of output tensors.
 */
#include "nvinfer_custom_parse_abi.h"
#include "nvinfer_test_parse_expect.h"

extern "C" bool NvDsInferParseCustomTest(std::vector<NvDsInferLayerInfo> const &outputLayersInfo,
                                         NvDsInferNetworkInfo const &networkInfo,
                                         NvDsInferParseDetectionParams const &detectionParams,
                                         std::vector<NvDsInferObjectDetectionInfo> &objectList)
{
    (void)outputLayersInfo;
    (void)networkInfo;
    (void)detectionParams;
    NvDsInferObjectDetectionInfo o{};
    o.classId = NVINFER_TEST_PARSE_CLASS_ID;
    o.left = NVINFER_TEST_PARSE_LEFT;
    o.top = NVINFER_TEST_PARSE_TOP;
    o.width = NVINFER_TEST_PARSE_WIDTH;
    o.height = NVINFER_TEST_PARSE_HEIGHT;
    o.detectionConfidence = NVINFER_TEST_PARSE_CONF;
    objectList.push_back(o);
    return true;
}

CHECK_CUSTOM_PARSE_FUNC_PROTOTYPE(NvDsInferParseCustomTest);
