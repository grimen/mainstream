/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "nvinfer_custom_parse_abi.h"

#include <atomic>
#include <cstdio>
#include <cstring>

extern "C" bool NvDsInferParseRetailPerson(const std::vector<NvDsInferLayerInfo> &outputLayersInfo,
                                           const NvDsInferNetworkInfo &networkInfo,
                                           const NvDsInferParseDetectionParams &detectionParams,
                                           std::vector<NvDsInferObjectDetectionInfo> &objectList)
{
    (void)outputLayersInfo;
    (void)networkInfo;
    (void)detectionParams;
    static std::atomic<unsigned> frame{0};
    const unsigned current = frame.fetch_add(1);
    std::fprintf(stderr, "RETAIL_BASKET_PRIMARY frame=%u\n", current);
    if (current >= 40)
        return true;
    NvDsInferObjectDetectionInfo person{};
    person.classId = 0;
    person.left = 930.0f;
    person.top = 500.0f + 18.0f * current;
    person.width = 80.0f;
    person.height = 160.0f;
    person.detectionConfidence = 0.95f;
    objectList.push_back(person);
    return true;
}

CHECK_CUSTOM_PARSE_FUNC_PROTOTYPE(NvDsInferParseRetailPerson);

extern "C" bool
NvDsInferParseBasketClassifier(const std::vector<NvDsInferLayerInfo> &outputLayersInfo,
                               const NvDsInferNetworkInfo &networkInfo, float classifierThreshold,
                               std::vector<NvDsInferAttribute> &attrList, std::string &descString)
{
    (void)outputLayersInfo;
    (void)networkInfo;
    (void)classifierThreshold;
    std::fprintf(stderr, "RETAIL_BASKET_BASKET\n");
    NvDsInferAttribute attribute{};
    attribute.attributeIndex = 0;
    attribute.attributeValue = 0;
    attribute.attributeConfidence = 0.9f;
    attribute.attributeLabel = strdup("hasBasket");
    attrList.push_back(attribute);
    descString = "hasBasket";
    return true;
}
