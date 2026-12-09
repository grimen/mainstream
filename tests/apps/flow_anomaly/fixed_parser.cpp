/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Fixed corridor for the unmodified anomaly app. The box is the known
 * travel of the generated object, in frame pixels, scaled into network
 * input pixels. The tensor is ignored on purpose: direction comes from nvof. */
#include "nvinfer_custom_parse_abi.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

extern "C" bool NvDsInferParseCustomAnomalyCorridor(
    std::vector<NvDsInferLayerInfo> const &outputLayersInfo,
    NvDsInferNetworkInfo const &networkInfo, NvDsInferParseDetectionParams const &detectionParams,
    std::vector<NvDsInferObjectDetectionInfo> &objectList)
{
    const char *spec = std::getenv("FLOW_ANOMALY_CORRIDOR");
    const char *frame_w_s = std::getenv("FLOW_ANOMALY_FRAME_W");
    const char *frame_h_s = std::getenv("FLOW_ANOMALY_FRAME_H");
    float left, top, width, height;
    float frame_w, frame_h;
    NvDsInferObjectDetectionInfo det;
    static int logged = 0;

    (void)outputLayersInfo;
    (void)detectionParams;
    if (!spec || std::sscanf(spec, "%f,%f,%f,%f", &left, &top, &width, &height) != 4)
        return false;
    if (!frame_w_s || !frame_h_s)
        return false;
    frame_w = (float)std::atoi(frame_w_s);
    frame_h = (float)std::atoi(frame_h_s);
    if (frame_w <= 0.f || frame_h <= 0.f || networkInfo.width == 0 || networkInfo.height == 0)
        return false;
    std::memset(&det, 0, sizeof det);
    det.classId = 0;
    det.detectionConfidence = 0.95f;
    det.left = left * ((float)networkInfo.width / frame_w);
    det.top = top * ((float)networkInfo.height / frame_h);
    det.width = width * ((float)networkInfo.width / frame_w);
    det.height = height * ((float)networkInfo.height / frame_h);
    det.rotation_angle = 0.f;
    objectList.push_back(det);
    if (!logged) {
        std::fprintf(stderr, "FLOW_ANOMALY_PARSER corridor=%s net=%ux%u\n", spec, networkInfo.width,
                     networkInfo.height);
        logged = 1;
    }
    return true;
}

CHECK_CUSTOM_PARSE_FUNC_PROTOTYPE(NvDsInferParseCustomAnomalyCorridor)
