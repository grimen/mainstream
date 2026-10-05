/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* CPU MOSSE/NCC + coarse color + HOG for NvDCF (papers, not NVIDIA blob). */
#ifndef MAINSTREAM_NVDCF_DCF_H
#define MAINSTREAM_NVDCF_DCF_H

#include "nvdstracker.h"

enum { DCF_FEAT = 32, DCF_COLOR_DIM = 64, DCF_HOG_DIM = 9 };

struct DcfAppearance {
    float gray[DCF_FEAT * DCF_FEAT];
    float color[DCF_COLOR_DIM];
    float hog[DCF_HOG_DIM];
    int valid;
    int has_color;
    int has_hog;
};

struct DcfFilter {
    float A_re[DCF_FEAT * DCF_FEAT];
    float A_im[DCF_FEAT * DCF_FEAT];
    float B[DCF_FEAT * DCF_FEAT];
    DcfAppearance tmpl;
    int inited;
};

void dcf_appearance_clear(DcfAppearance *a);
/* False when the surface pointer is not a CPU-readable span. Callers must
 * not sample pixels in that case; the tracker still has the detection box. */
int dcf_surface_host_readable(const NvBufSurfaceParams *surface);

int dcf_extract(const NvMOTFrame *frame, const NvMOTRect &bb, DcfAppearance *out);
void dcf_filter_init(DcfFilter *f, const DcfAppearance &a, float gaussian_sigma);
void dcf_filter_update(DcfFilter *f, const DcfAppearance &a, float lr, float gaussian_sigma);
float dcf_ncc(const float *a, const float *b, int n);
float dcf_color_sim(const DcfAppearance &a, const DcfAppearance &b);
float dcf_hog_sim(const DcfAppearance &a, const DcfAppearance &b);
float dcf_peak_response(const DcfFilter &f, const DcfAppearance &a);
int dcf_localize(const DcfFilter &f, const NvMOTFrame *frame, const NvMOTRect &pred,
                 float pad_scale, NvMOTRect *out, float *conf);

#endif
