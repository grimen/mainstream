// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
//
// Fault-injection custom parser + plugin fixture for Tier 4c1 coverage.
#include "mainstream_yolo_gpu_abi.h"
#include "nvinfer_custom_parse_abi.h"
#include "nvinfer_plugin_abi.h"

#include <cstdlib>
#include <cstring>
#include <glib.h>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

int g_plugin_mode = 0; /* 0=valid, 1=get false + throw destroy, 2=bad abi + throw destroy */

int ok_enqueue(NvDsInferHipPlugin *, void *, void *const *, int, int, const int64_t *, int)
{
    return 0;
}

NvDsInferHipPlugin g_ok_plugin = {NVINFER_HIP_PLUGIN_ABI, ok_enqueue};

NvDsInferHipPlugin *ok_create(NvDsInferHipPluginFactory *, const char *)
{
    return &g_ok_plugin;
}

NvDsInferHipPluginFactory g_valid_fac = {NVINFER_HIP_PLUGIN_ABI, ok_create};
NvDsInferHipPluginFactory g_bad_abi_fac = {999, ok_create};

}  // namespace

extern "C" {

void fault_plugin_set_mode(int mode)
{
    g_plugin_mode = mode;
}

int mainstream_yolo_gpu_decode_abi(void *)
{
    throw std::runtime_error("yolo abi throw");
}

bool ParseBboxThrow(std::vector<NvDsInferLayerInfo> const &, NvDsInferNetworkInfo const &,
                    NvDsInferParseDetectionParams const &,
                    std::vector<NvDsInferObjectDetectionInfo> &)
{
    throw std::runtime_error("bbox throw");
}

bool ParseBboxFalse(std::vector<NvDsInferLayerInfo> const &, NvDsInferNetworkInfo const &,
                    NvDsInferParseDetectionParams const &,
                    std::vector<NvDsInferObjectDetectionInfo> &)
{
    return false;
}

bool ParseClassifierThrow(std::vector<NvDsInferLayerInfo> const &, NvDsInferNetworkInfo const &,
                          float, std::vector<NvDsInferAttribute> &, std::string &)
{
    throw std::runtime_error("classifier throw");
}

bool ParseClassifierFalseWithAttr(std::vector<NvDsInferLayerInfo> const &,
                                  NvDsInferNetworkInfo const &, float,
                                  std::vector<NvDsInferAttribute> &attrs, std::string &)
{
    NvDsInferAttribute a = {};
    a.attributeIndex = 0;
    a.attributeValue = 1;
    a.attributeConfidence = 0.9f;
    a.attributeLabel = strdup("discarded");
    attrs.push_back(a);
    return false;
}

bool ParseSegThrow(std::vector<NvDsInferLayerInfo> const &, NvDsInferNetworkInfo const &, float,
                   unsigned int, int *, float *&)
{
    throw std::runtime_error("seg throw");
}

bool ParseSegFalseSwapPmap(std::vector<NvDsInferLayerInfo> const &, NvDsInferNetworkInfo const &,
                           float, unsigned int, int *, float *&prob_map)
{
    prob_map = g_new0(float, 1);
    return false;
}

bool ParseSegOk(std::vector<NvDsInferLayerInfo> const &, NvDsInferNetworkInfo const &, float,
                unsigned int, int *, float *&)
{
    return true;
}

bool ParseMaskThrow(std::vector<NvDsInferLayerInfo> const &, NvDsInferNetworkInfo const &,
                    NvDsInferParseDetectionParams const &, std::vector<NvDsInferInstanceMaskInfo> &)
{
    throw std::runtime_error("mask throw");
}

bool ParseMaskFalseWithMask(std::vector<NvDsInferLayerInfo> const &, NvDsInferNetworkInfo const &,
                            NvDsInferParseDetectionParams const &,
                            std::vector<NvDsInferInstanceMaskInfo> &objs)
{
    NvDsInferInstanceMaskInfo m = {};
    m.mask = static_cast<float *>(std::malloc(sizeof(float) * 4));
    m.mask_width = 2;
    m.mask_height = 2;
    m.mask_size = sizeof(float) * 4;
    objs.push_back(m);
    return false;
}

bool NvDsInferPluginFactoryRuntimeGet(NvDsInferHipPluginFactory **out)
{
    if (g_plugin_mode == 1) {
        *out = &g_valid_fac;
        return false;
    }
    if (g_plugin_mode == 2) {
        *out = &g_bad_abi_fac;
        return true;
    }
    *out = &g_valid_fac;
    return true;
}

void NvDsInferPluginFactoryRuntimeDestroy(NvDsInferHipPluginFactory *)
{
    if (g_plugin_mode == 1 || g_plugin_mode == 2)
        throw std::runtime_error("destroy throw");
}

bool NvDsInferInitializeInputLayers(std::vector<NvDsInferLayerInfo> const &layers,
                                    NvDsInferNetworkInfo const &, unsigned int)
{
    if (!layers.empty() && layers[0].buffer) {
        auto *buf = static_cast<float *>(layers[0].buffer);
        buf[0] = 640.f;
        buf[1] = 480.f;
    }
    return true;
}

}  // extern "C"
