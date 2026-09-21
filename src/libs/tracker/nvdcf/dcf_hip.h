/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* HIP NCC / crop for NvDCF. Stubs return 0 when HIP is absent. */
#ifndef MAINSTREAM_NVDCF_HIP_H
#define MAINSTREAM_NVDCF_HIP_H

#ifdef __cplusplus
extern "C" {
#endif

int nvdcf_hip_available(void);
unsigned long long nvdcf_hip_hits(void);
void nvdcf_hip_set_gpu(int gpu_id);

/* boxes: ndet * {x,y,w,h}. crops: ndet * feat * feat grayscale. rgba_is_device
 * is 1 when rgba is a HIP device pointer. */
int nvdcf_hip_crop_gray(const unsigned char *rgba, int pitch, int fw, int fh, int rgba_is_device,
                        const float *boxes, int ndet, int feat, float *crops_host);

/* templates/crops are host feat*feat grayscale; scores is ntrack * ndet. */
int nvdcf_hip_ncc(const float *templates, int ntrack, const float *crops, int ndet, int feat,
                  float *scores);

#ifdef __cplusplus
}
#endif

#endif
