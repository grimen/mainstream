/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* mainstream change (#467): single-view 3D mapping for the unmodified tracker
 * config. The pinned YAML keeps outputConvexHull: 0 and the CUDA/VPI keys.
 * stateEstimatorType 3 still writes cylindrical convex hulls. Absolute
 * /opt/nvidia/deepstream/deepstream paths rewrite through MAINSTREAM_SAMPLE_ROOT.
 * visualTrackerType 2 and useVPICropScaler stay on this HIP/CPU NvDCF crop.
 */
#ifndef MAINSTREAM_NVDCF_SV3DT_H
#define MAINSTREAM_NVDCF_SV3DT_H

#include <stdint.h>

struct Sv3dt;

struct Sv3dtTarget {
    uint64_t id;
    int class_id;
    float x, y, w, h, confidence;
    int confirmed;
};

/* *out is null when the config is not single-view 3D. False means a 3D config
 * was present and the open camera or model mapping failed. */
bool sv3dt_open(const char *config_path, Sv3dt **out);
void sv3dt_observe(Sv3dt *sv, uint32_t stream_id, uint32_t frame_num, const uint8_t *pixels,
                   int pitch, int width, int height, int color_format, const Sv3dtTarget *targets,
                   int ntargets);
void sv3dt_close(Sv3dt *sv);

/* mainstream change (#468): ground-plane foot of one box. stream_id selects
 * the cameraModelFilepath entry. False when this config has no camera. */
bool sv3dt_project(const Sv3dt *sv, uint32_t stream_id, float x, float y, float w, float h,
                   double *world_x, double *world_y);
/* YAML maxPeerToPredDistance4Fusion, or a negative value when the key is absent. */
double sv3dt_fusion_distance(const Sv3dt *sv);

#endif
