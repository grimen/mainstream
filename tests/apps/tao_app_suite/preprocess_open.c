/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Open nvdspreprocess ABI. Returning 0 leaves the staged tensor untouched.
 * nvinfer keeps input-tensor-meta off, so the detector still scales the frame. */
#include <stddef.h>

struct CustomPrepRoi {
    int source_id;
    int frame_num;
    unsigned long long pts;
    float left, top, width, height;
};

static int g_ready = 1;

void *initLib(const char *config_path)
{
    (void)config_path;
    return &g_ready;
}

int CustomAsyncTransformation(const struct CustomPrepRoi *rois, int nroi, int processing_w,
                              int processing_h)
{
    (void)rois;
    (void)nroi;
    (void)processing_w;
    (void)processing_h;
    return 0;
}

int CustomTensorPreparation(void *ctx, float *nchw, int n, int c, int h, int w,
                            const struct CustomPrepRoi *rois, int nroi)
{
    (void)ctx;
    (void)nchw;
    (void)n;
    (void)c;
    (void)h;
    (void)w;
    (void)rois;
    (void)nroi;
    return 0;
}
