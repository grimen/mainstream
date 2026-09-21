/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "mask_hip.h"

#ifndef MAINSTREAM_HAVE_HIP
int masktracker_hip_available(void)
{
    return 0;
}

unsigned long long masktracker_hip_hits(void)
{
    return 0;
}

void masktracker_hip_set_gpu(int gpu_id)
{
    (void)gpu_id;
}

int masktracker_hip_iou(const float *a, int ntrack, const float *b, int ndet, int feat,
                        float *scores)
{
    (void)a;
    (void)ntrack;
    (void)b;
    (void)ndet;
    (void)feat;
    (void)scores;
    return 0;
}
#endif
