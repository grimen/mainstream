/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "dcf_hip.h"

#ifndef MAINSTREAM_HAVE_HIP
int nvdcf_hip_available(void)
{
    return 0;
}

unsigned long long nvdcf_hip_hits(void)
{
    return 0;
}

void nvdcf_hip_set_gpu(int gpu_id)
{
    (void)gpu_id;
}

int nvdcf_hip_crop_gray(const unsigned char *rgba, int pitch, int fw, int fh, int rgba_is_device,
                        const float *boxes, int ndet, int feat, float *crops_host)
{
    (void)rgba;
    (void)pitch;
    (void)fw;
    (void)fh;
    (void)rgba_is_device;
    (void)boxes;
    (void)ndet;
    (void)feat;
    (void)crops_host;
    return 0;
}

int nvdcf_hip_ncc(const float *templates, int ntrack, const float *crops, int ndet, int feat,
                  float *scores)
{
    (void)templates;
    (void)ntrack;
    (void)crops;
    (void)ndet;
    (void)feat;
    (void)scores;
    return 0;
}

int nvdcf_hip_ptr_is_device(const void *ptr)
{
    (void)ptr;
    return 0;
}

int nvdcf_hip_d2h(const void *dev, void *host, size_t bytes)
{
    (void)dev;
    (void)host;
    (void)bytes;
    return 0;
}
#endif
