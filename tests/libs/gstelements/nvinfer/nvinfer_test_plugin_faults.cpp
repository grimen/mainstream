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
int g_plugin_init_fail = 0;
int g_plugin_enqueue_fail = 0;
int g_plugin_yolo_abi_ok = 0;

int ok_enqueue(NvDsInferHipPlugin *, void *, void *const *, int, int, const int64_t *, int)
{
    return g_plugin_enqueue_fail ? -1 : 0;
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

void fault_plugin_set_flags(int init_fail, int enqueue_fail, int yolo_abi_ok)
{
    g_plugin_init_fail = init_fail;
    g_plugin_enqueue_fail = enqueue_fail;
    g_plugin_yolo_abi_ok = yolo_abi_ok;
}

uint32_t mainstream_yolo_gpu_decode_abi(void *)
{
    if (g_plugin_yolo_abi_ok)
        return MAINSTREAM_YOLO_GPU_CHANNEL_MAJOR_V1;
    throw std::runtime_error("yolo abi throw");
}

bool ParseBboxOk(std::vector<NvDsInferLayerInfo> const &, NvDsInferNetworkInfo const &,
                 NvDsInferParseDetectionParams const &,
                 std::vector<NvDsInferObjectDetectionInfo> &objs)
{
    NvDsInferObjectDetectionInfo o = {};
    o.classId = 0;
    o.left = 1.f;
    o.top = 1.f;
    o.width = 4.f;
    o.height = 4.f;
    o.detectionConfidence = 0.9f;
    objs.push_back(o);
    return true;
}

bool ParseClassifierOk(std::vector<NvDsInferLayerInfo> const &, NvDsInferNetworkInfo const &, float,
                       std::vector<NvDsInferAttribute> &attrs, std::string &)
{
    NvDsInferAttribute a1 = {};
    a1.attributeIndex = 0;
    a1.attributeValue = 0;
    a1.attributeConfidence = 0.9f;
    a1.attributeLabel = strdup("sedan");
    attrs.push_back(a1);
    NvDsInferAttribute a2 = {};
    a2.attributeIndex = 1;
    a2.attributeValue = 1;
    a2.attributeConfidence = 0.8f;
    a2.attributeLabel = strdup("blue");
    attrs.push_back(a2);
    return true;
}

bool ParseMaskOkFiltered(std::vector<NvDsInferLayerInfo> const &, NvDsInferNetworkInfo const &,
                         NvDsInferParseDetectionParams const &,
                         std::vector<NvDsInferInstanceMaskInfo> &objs)
{
    NvDsInferInstanceMaskInfo bad_cls = {};
    bad_cls.classId = 99;
    bad_cls.detectionConfidence = 0.9f;
    objs.push_back(bad_cls);

    NvDsInferInstanceMaskInfo low_conf = {};
    low_conf.classId = 0;
    low_conf.detectionConfidence = 0.01f;
    objs.push_back(low_conf);

    NvDsInferInstanceMaskInfo good = {};
    good.classId = 0;
    good.left = 1.f;
    good.top = 1.f;
    good.width = 4.f;
    good.height = 4.f;
    good.detectionConfidence = 0.9f;
    good.mask = static_cast<float *>(std::malloc(sizeof(float) * 4));
    good.mask_width = 2;
    good.mask_height = 2;
    good.mask_size = sizeof(float) * 4;
    objs.push_back(good);
    return true;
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
    if (g_plugin_init_fail)
        return false;
    if (!layers.empty() && layers[0].buffer) {
        auto *buf = static_cast<float *>(layers[0].buffer);
        buf[0] = 640.f;
        buf[1] = 480.f;
    }
    return true;
}

}  // extern "C"
