/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Fixture custom bbox parser .so that exposes what it was given. Frozen
 * prototype NvDsInferParseCustomFunc via nvinfer_custom_parse_abi.h. Each call
 * records the first float of the first output layer, so a test can tell which
 * sample of a batched output the parser saw, then returns the contract bbox.
 */
#include "nvinfer_custom_parse_abi.h"
#include "nvinfer_test_parse_expect.h"

#include <cmath>
#include <mutex>

#define SLICE_RECORD_MAX 64

static std::mutex slice_mutex;
static float slice_values[SLICE_RECORD_MAX];
static int slice_calls;

extern "C" void NvDsInferTestSliceReset()
{
    std::lock_guard<std::mutex> lock(slice_mutex);
    slice_calls = 0;
}

/* Parser calls since the last reset, including any that were not recorded. */
extern "C" int NvDsInferTestSliceCalls()
{
    std::lock_guard<std::mutex> lock(slice_mutex);
    return slice_calls;
}

/* First output value seen by call `index` (0-based); NAN when out of range or
 * when that call had no readable float layer. */
extern "C" float NvDsInferTestSliceValue(int index)
{
    std::lock_guard<std::mutex> lock(slice_mutex);
    if (index < 0 || index >= slice_calls || index >= SLICE_RECORD_MAX)
        return NAN;
    return slice_values[index];
}

extern "C" bool NvDsInferParseSliceTest(std::vector<NvDsInferLayerInfo> const &outputLayersInfo,
                                        NvDsInferNetworkInfo const &networkInfo,
                                        NvDsInferParseDetectionParams const &detectionParams,
                                        std::vector<NvDsInferObjectDetectionInfo> &objectList)
{
    (void)networkInfo;
    (void)detectionParams;
    float first = NAN;
    if (!outputLayersInfo.empty() && outputLayersInfo[0].buffer &&
        outputLayersInfo[0].dataType == FLOAT)
        first = static_cast<const float *>(outputLayersInfo[0].buffer)[0];
    {
        std::lock_guard<std::mutex> lock(slice_mutex);
        if (slice_calls < SLICE_RECORD_MAX)
            slice_values[slice_calls] = first;
        slice_calls++;
    }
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

CHECK_CUSTOM_PARSE_FUNC_PROTOTYPE(NvDsInferParseSliceTest);
