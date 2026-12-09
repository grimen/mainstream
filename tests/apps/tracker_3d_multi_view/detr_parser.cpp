/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * NvDsInferParseCustomDDETRTAO for the PeopleNet Transformer config.
 * Same contract as the sample parser: pred_boxes cxcywh and pred_logits,
 * class 0 dropped, sigmoid confidence, pre-cluster threshold.
 */
#include "nvinfer_custom_parse_abi.h"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <map>
#include <string>

namespace {
float clip_coord(float value, float lo, float hi)
{
    return std::max(lo, std::min(value, hi));
}
}  // namespace

extern "C" bool NvDsInferParseCustomDDETRTAO(
    std::vector<NvDsInferLayerInfo> const &outputLayersInfo, NvDsInferNetworkInfo const &networkInfo,
    NvDsInferParseDetectionParams const &detectionParams,
    std::vector<NvDsInferObjectDetectionInfo> &objectList)
{
    auto layerFinder = [&outputLayersInfo](const std::string &name) -> const NvDsInferLayerInfo * {
        for (auto &layer : outputLayersInfo) {
            if (layer.dataType == FLOAT && layer.layerName && name == layer.layerName)
                return &layer;
        }
        return nullptr;
    };
    const NvDsInferLayerInfo *boxLayer = layerFinder("pred_boxes");
    const NvDsInferLayerInfo *classLayer = layerFinder("pred_logits");
    if (!boxLayer || !classLayer || !boxLayer->buffer || !classLayer->buffer) {
        std::cerr << "ERROR: some layers missing or unsupported data types in output tensors\n";
        return false;
    }
    const int keep_top_k = 200;
    const unsigned numDetections = classLayer->inferDims.d[0];
    const unsigned numClasses = classLayer->inferDims.numDims > 1 ? classLayer->inferDims.d[1] : 0;
    if (numClasses == 0)
        return false;
    const float *logits = static_cast<const float *>(classLayer->buffer);
    const float *boxes = static_cast<const float *>(boxLayer->buffer);
    std::map<float, NvDsInferObjectDetectionInfo> ordered;
    for (unsigned idx = 0; idx < numDetections; idx++) {
        NvDsInferObjectDetectionInfo res{};
        const unsigned class_layer_idx = idx * numClasses;
        const float *row = logits + class_layer_idx;
        res.classId = static_cast<unsigned>(std::max_element(row, row + numClasses) - row);
        res.detectionConfidence = row[res.classId];
        res.detectionConfidence = 1.f / (1.f + std::exp(-res.detectionConfidence));
        if (res.classId == 0 || res.classId >= detectionParams.perClassPreclusterThreshold.size() ||
            res.detectionConfidence < detectionParams.perClassPreclusterThreshold[res.classId])
            continue;
        const unsigned box_layer_idx = idx * 4;
        const float cx = boxes[box_layer_idx + 0];
        const float cy = boxes[box_layer_idx + 1];
        const float w = boxes[box_layer_idx + 2];
        const float h = boxes[box_layer_idx + 3];
        float x1 = (cx - w / 2.f) * static_cast<float>(networkInfo.width);
        float y1 = (cy - h / 2.f) * static_cast<float>(networkInfo.height);
        float x2 = x1 + w * static_cast<float>(networkInfo.width);
        float y2 = y1 + h * static_cast<float>(networkInfo.height);
        const float max_w = static_cast<float>(networkInfo.width) - 1.f;
        const float max_h = static_cast<float>(networkInfo.height) - 1.f;
        x1 = clip_coord(x1, 0.f, max_w);
        x2 = clip_coord(x2, 0.f, max_w);
        y1 = clip_coord(y1, 0.f, max_h);
        y2 = clip_coord(y2, 0.f, max_h);
        res.left = x1;
        res.top = y1;
        res.width = x2 - x1;
        res.height = y2 - y1;
        if (!(res.width > 0.f) || !(res.height > 0.f))
            continue;
        ordered[res.detectionConfidence] = res;
    }
    int kept = 0;
    for (auto it = ordered.rbegin(); it != ordered.rend() && kept < keep_top_k; ++it, ++kept) {
        if (it->second.classId != 0)
            objectList.push_back(it->second);
    }
    return true;
}

CHECK_CUSTOM_PARSE_FUNC_PROTOTYPE(NvDsInferParseCustomDDETRTAO);
