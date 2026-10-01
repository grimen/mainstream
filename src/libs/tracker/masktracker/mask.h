/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Instance-mask views for MaskTracker association (not SAM2). */
#ifndef MAINSTREAM_MASKTRACKER_MASK_H
#define MAINSTREAM_MASKTRACKER_MASK_H

#include "nvdstracker.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { MASKTRACKER_FEAT = 32 };
#define MASKTRACKER_MASK_MAGIC 0x4D54524Bu /* 'MTRK' */

/* Optional pPreservedData tag for unit tests (gst-nvtracker passes NvDsObjectMeta*).
 * All mask payload pointers are borrowed: the caller keeps them alive until
 * NvMOT_Process returns. The tracker stores only a fixed-size raster copy. */
typedef struct MaskTrackerMask {
    uint32_t magic;
    float *data;
    const int *class_map;
    uint32_t width;
    uint32_t height;
    float threshold;
    uint32_t classes;
    uint32_t size_bytes; /* required byte extent of data or class_map */
} MaskTrackerMask;

/* Layout of frozen NvDsInferSegmentationMeta (includes/gstnvdsinfer.h). That
 * header pulls GstBuffer / nvdsinfer C++ and is not included here. */
typedef struct MaskTrackerSegMeta {
    unsigned classes;
    unsigned width;
    unsigned height;
    int *class_map;
    float *class_probabilities_map;
    void *priv_data;
    int unique_id;
} MaskTrackerSegMeta;

typedef struct MaskSrc {
    const float *f32;
    const int *i32;
    uint32_t w;
    uint32_t h;
    float thresh;
    int class_id;
    int valid;
} MaskSrc;

int masktracker_extract(const NvMOTObjToTrack *o, MaskSrc *out);
void masktracker_to_feat(const MaskSrc *s, const NvMOTRect *bb, uint32_t frame_w, uint32_t frame_h,
                         float *out);
float masktracker_iou(const float *a, const float *b, int n);

#ifdef __cplusplus
}
#endif

#endif
