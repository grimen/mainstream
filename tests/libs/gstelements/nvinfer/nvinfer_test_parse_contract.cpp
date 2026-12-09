/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Fixture NvDsInferParseCustomFunc .so for the custom-parser contract test. Frozen
 * prototype (includes/nvdsinfer_custom_impl.h) via nvinfer_custom_parse_abi.h,
 * no TensorRT. Each parser returns a fixed object list; every call records
 * what nvinfer handed in so the test can check the layer/params contract.
 */
#include "nvinfer_custom_parse_abi.h"
#include "nvinfer_test_parse_contract.h"

#include <string.h>

static NvInferTestParseRecord g_rec;

extern "C" const NvInferTestParseRecord *nvinfer_test_parse_record(void)
{
    return &g_rec;
}

extern "C" void nvinfer_test_parse_reset(void)
{
    memset(&g_rec, 0, sizeof g_rec);
}

static void record(std::vector<NvDsInferLayerInfo> const &layers, NvDsInferNetworkInfo const &net,
                   NvDsInferParseDetectionParams const &det)
{
    g_rec.calls++;
    g_rec.n_layers = (int)layers.size();
    for (size_t i = 0; i < layers.size() && i < NVINFER_TEST_REC_MAX_LAYERS; i++) {
        NvInferTestParseLayer &r = g_rec.layers[i];
        r.num_dims = layers[i].inferDims.numDims;
        for (unsigned d = 0; d < layers[i].inferDims.numDims && d < NVDSINFER_MAX_DIMS; d++)
            r.d[d] = layers[i].inferDims.d[d];
        r.num_elements = layers[i].inferDims.numElements;
        r.is_input = layers[i].isInput;
        r.data_type = (int)layers[i].dataType;
        r.first = layers[i].buffer ? ((const float *)layers[i].buffer)[0] : -1.f;
        strncpy(r.name, layers[i].layerName ? layers[i].layerName : "", sizeof r.name - 1);
    }
    g_rec.net_w = net.width;
    g_rec.net_h = net.height;
    g_rec.net_c = net.channels;
    g_rec.num_classes = det.numClassesConfigured;
    g_rec.n_pre = (unsigned)det.perClassPreclusterThreshold.size();
    g_rec.pre0 =
        det.perClassPreclusterThreshold.empty() ? -1.f : det.perClassPreclusterThreshold[0];
}

static NvDsInferObjectDetectionInfo mk(unsigned cls, float l, float t, float w, float h, float conf,
                                       float rot)
{
    NvDsInferObjectDetectionInfo o{};
    o.classId = cls;
    o.left = l;
    o.top = t;
    o.width = w;
    o.height = h;
    o.detectionConfidence = conf;
    o.rotation_angle = rot;
    return o;
}

/* Records inputs, returns nothing. */
extern "C" bool NvDsInferParseCustomRecord(std::vector<NvDsInferLayerInfo> const &outputLayersInfo,
                                           NvDsInferNetworkInfo const &networkInfo,
                                           NvDsInferParseDetectionParams const &detectionParams,
                                           std::vector<NvDsInferObjectDetectionInfo> &objectList)
{
    record(outputLayersInfo, networkInfo, detectionParams);
    (void)objectList;
    return true;
}

/* One box in network-input pixel space (NVINFER_TEST_NETBOX_*). */
extern "C" bool NvDsInferParseCustomNetBox(std::vector<NvDsInferLayerInfo> const &outputLayersInfo,
                                           NvDsInferNetworkInfo const &networkInfo,
                                           NvDsInferParseDetectionParams const &detectionParams,
                                           std::vector<NvDsInferObjectDetectionInfo> &objectList)
{
    record(outputLayersInfo, networkInfo, detectionParams);
    objectList.push_back(mk(NVINFER_TEST_NETBOX_CLASS, NVINFER_TEST_NETBOX_LEFT,
                            NVINFER_TEST_NETBOX_TOP, NVINFER_TEST_NETBOX_WIDTH,
                            NVINFER_TEST_NETBOX_HEIGHT, 0.9f, 0.f));
    return true;
}

/* Raw parser output that nvinfer must threshold before clustering. */
extern "C" bool NvDsInferParseCustomMixed(std::vector<NvDsInferLayerInfo> const &outputLayersInfo,
                                          NvDsInferNetworkInfo const &networkInfo,
                                          NvDsInferParseDetectionParams const &detectionParams,
                                          std::vector<NvDsInferObjectDetectionInfo> &objectList)
{
    record(outputLayersInfo, networkInfo, detectionParams);
    /* keep: in range, above pre-cluster-threshold */
    objectList.push_back(mk(NVINFER_TEST_MIX_KEEP_CLASS, 10.f, 10.f, 20.f, 20.f, 0.9f, 0.f));
    /* drop: below pre-cluster-threshold (0.25) */
    objectList.push_back(mk(NVINFER_TEST_MIX_KEEP_CLASS, 60.f, 60.f, 20.f, 20.f, 0.1f, 0.f));
    /* drop: classId >= num-detected-classes (80) */
    objectList.push_back(mk(NVINFER_TEST_MIX_OOR_CLASS, 100.f, 10.f, 20.f, 20.f, 0.95f, 0.f));
    /* keep: oriented box, angle in radians */
    objectList.push_back(
        mk(NVINFER_TEST_MIX_OBB_CLASS, 40.f, 40.f, 30.f, 10.f, 0.8f, NVINFER_TEST_MIX_OBB_RAD));
    /* keep: negative left/top clamp to 0 */
    objectList.push_back(mk(NVINFER_TEST_MIX_NEG_CLASS, -4.f, -2.f, 20.f, 20.f, 0.7f, 0.f));
    return true;
}

CHECK_CUSTOM_PARSE_FUNC_PROTOTYPE(NvDsInferParseCustomRecord);
CHECK_CUSTOM_PARSE_FUNC_PROTOTYPE(NvDsInferParseCustomNetBox);
CHECK_CUSTOM_PARSE_FUNC_PROTOTYPE(NvDsInferParseCustomMixed);

extern "C" bool NvDsInferClassiferParseCustomRecord(
    std::vector<NvDsInferLayerInfo> const &outputLayersInfo,
    NvDsInferNetworkInfo const &networkInfo, float classifierThreshold,
    std::vector<NvDsInferAttribute> &attrList, std::string &descString)
{
    (void)classifierThreshold;
    (void)attrList;
    (void)descString;
    g_rec.calls++;
    g_rec.n_layers = (int)outputLayersInfo.size();
    for (size_t i = 0; i < outputLayersInfo.size() && i < NVINFER_TEST_REC_MAX_LAYERS; i++) {
        const auto &layer = outputLayersInfo[i];
        NvInferTestParseLayer &r = g_rec.layers[i];
        r.data_type = (int)layer.dataType;
        r.first = layer.buffer ? (layer.dataType == INT32 ? (float)((const int *)layer.buffer)[0]
                                                          : ((const float *)layer.buffer)[0])
                               : -1.f;
        strncpy(r.name, layer.layerName ? layer.layerName : "", sizeof r.name - 1);
    }
    g_rec.net_w = networkInfo.width;
    g_rec.net_h = networkInfo.height;
    g_rec.net_c = networkInfo.channels;
    return true;
}
