/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* HIP pairwise mask IoU. Stubs return 0 when HIP is absent. */
#ifndef MAINSTREAM_MASKTRACKER_HIP_H
#define MAINSTREAM_MASKTRACKER_HIP_H

#ifdef __cplusplus
extern "C" {
#endif

int masktracker_hip_available(void);
unsigned long long masktracker_hip_hits(void);
void masktracker_hip_set_gpu(int gpu_id);

/* a: ntrack * feat * feat, b: ndet * feat * feat, scores: ntrack * ndet. */
int masktracker_hip_iou(const float *a, int ntrack, const float *b, int ndet, int feat,
                        float *scores);

#ifdef __cplusplus
}
#endif

#endif
