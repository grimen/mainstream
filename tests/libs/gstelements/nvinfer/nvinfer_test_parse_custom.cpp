/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Fixture custom bbox parser .so. Frozen prototype NvDsInferParseCustomFunc
 * (includes/nvdsinfer_custom_impl.h) via nvinfer_custom_parse_abi.h — no
 * TensorRT. Returns one known bbox regardless of output tensors.
 */
#include "nvinfer_custom_parse_abi.h"
#include "nvinfer_test_parse_expect.h"

#include <string.h>
#include <unistd.h>
#include <chrono>
#include <condition_variable>
#include <climits>
#include <mutex>

static int classifier_calls;
static int classifier_delay_us;
static int classifier_label_by_call;
static std::mutex classifier_gate_mutex;
static std::condition_variable classifier_gate_cv;
static int classifier_gate_release_through = INT_MAX;
static int classifier_gate_entered;
static int classifier_gate_completed;
static int detection_class_id = NVINFER_TEST_PARSE_CLASS_ID;
static void (*bbox_hook)(int);
static void (*output_hook)(const void *, int, size_t);
extern "C" void NvDsInferTestOutputHook(void (*hook)(const void *, int, size_t))
{
    output_hook = hook;
}

extern "C" void NvDsInferTestBboxHook(void (*hook)(int))
{
    bbox_hook = hook;
}
extern "C" void NvDsInferTestDetectionClass(int class_id)
{
    detection_class_id = class_id;
}
extern "C" int NvDsInferTestClassifierCalls()
{
    std::lock_guard<std::mutex> lock(classifier_gate_mutex);
    return classifier_calls;
}
extern "C" void NvDsInferTestResetClassifierCalls()
{
    std::lock_guard<std::mutex> lock(classifier_gate_mutex);
    classifier_calls = 0;
}
extern "C" void NvDsInferTestClassifierDelay(int usec)
{
    classifier_delay_us = usec;
}
extern "C" void NvDsInferTestClassifierLabelByCall(int enabled)
{
    classifier_label_by_call = enabled;
}
extern "C" void NvDsInferTestClassifierGateReset()
{
    std::lock_guard<std::mutex> lock(classifier_gate_mutex);
    classifier_gate_entered = 0;
    classifier_gate_completed = 0;
    classifier_gate_release_through = 0;
}
extern "C" void NvDsInferTestClassifierGateReleaseThrough(int call)
{
    std::lock_guard<std::mutex> lock(classifier_gate_mutex);
    if (call > classifier_gate_release_through)
        classifier_gate_release_through = call;
    classifier_gate_cv.notify_all();
}
extern "C" int NvDsInferTestClassifierGateWaitEntered(int count, int timeout_ms)
{
    std::unique_lock<std::mutex> lock(classifier_gate_mutex);
    return classifier_gate_cv.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                                       [count] { return classifier_gate_entered >= count; });
}
extern "C" int NvDsInferTestClassifierGateWaitCompleted(int count, int timeout_ms)
{
    std::unique_lock<std::mutex> lock(classifier_gate_mutex);
    return classifier_gate_cv.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                                       [count] { return classifier_gate_completed >= count; });
}

extern "C" bool NvDsInferParseCustomTest(std::vector<NvDsInferLayerInfo> const &outputLayersInfo,
                                         NvDsInferNetworkInfo const &networkInfo,
                                         NvDsInferParseDetectionParams const &detectionParams,
                                         std::vector<NvDsInferObjectDetectionInfo> &objectList)
{
    if (bbox_hook)
        bbox_hook(1);
    if (output_hook && !outputLayersInfo.empty()) {
        const auto &layer = outputLayersInfo[0];
        output_hook(layer.buffer, static_cast<int>(layer.dataType), layer.inferDims.numElements);
    }
    (void)outputLayersInfo;
    (void)networkInfo;
    (void)detectionParams;
    NvDsInferObjectDetectionInfo o{};
    o.classId = detection_class_id;
    o.left = NVINFER_TEST_PARSE_LEFT;
    o.top = NVINFER_TEST_PARSE_TOP;
    o.width = NVINFER_TEST_PARSE_WIDTH;
    o.height = NVINFER_TEST_PARSE_HEIGHT;
    o.detectionConfidence = NVINFER_TEST_PARSE_CONF;
    objectList.push_back(o);
    if (bbox_hook)
        bbox_hook(0);
    return true;
}

CHECK_CUSTOM_PARSE_FUNC_PROTOTYPE(NvDsInferParseCustomTest);

extern "C" bool NvDsInferClassiferParseCustomTest(
    std::vector<NvDsInferLayerInfo> const &outputLayersInfo,
    NvDsInferNetworkInfo const &networkInfo, float classifierThreshold,
    std::vector<NvDsInferAttribute> &attrList, std::string &descString)
{
    int call;
    {
        std::unique_lock<std::mutex> lock(classifier_gate_mutex);
        call = ++classifier_calls;
        classifier_gate_entered++;
        classifier_gate_cv.notify_all();
        classifier_gate_cv.wait(lock, [call] { return call <= classifier_gate_release_through; });
    }
    if (classifier_delay_us > 0)
        usleep((useconds_t)classifier_delay_us);
    (void)outputLayersInfo;
    (void)networkInfo;
    (void)classifierThreshold;
    NvDsInferAttribute a{};
    a.attributeIndex = 0;
    a.attributeValue = classifier_label_by_call ? call : 3;
    a.attributeConfidence = 0.9f;
    a.attributeLabel = strdup("sedan");
    attrList.push_back(a);
    descString = "sedan";
    {
        std::lock_guard<std::mutex> lock(classifier_gate_mutex);
        classifier_gate_completed++;
        classifier_gate_cv.notify_all();
    }
    return true;
}
