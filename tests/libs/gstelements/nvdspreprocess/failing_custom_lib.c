/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Open custom-lib ABI (custom_preprocess.h) built in failing variants.
 * FAIL_MODE selects which documented entry point is missing or reports
 * failure, so the plugin's handling of each can be checked:
 *   1  CustomTensorPreparation is not exported
 *   2  initLib returns NULL
 *   3  CustomAsyncTransformation returns non-zero
 *   4  CustomTensorPreparation returns non-zero
 */
#include "custom_preprocess.h"

#ifndef FAIL_MODE
#error "FAIL_MODE must be set"
#endif

void *initLib(const char *config_path)
{
    (void)config_path;
#if FAIL_MODE == 2
    return NULL;
#else
    return (void *)1;
#endif
}

int CustomAsyncTransformation(const CustomPrepRoi *rois, int nroi, int processing_w,
                              int processing_h)
{
    (void)rois;
    (void)nroi;
    (void)processing_w;
    (void)processing_h;
#if FAIL_MODE == 3
    return 1;
#else
    return 0;
#endif
}

#if FAIL_MODE != 1
int CustomTensorPreparation(void *ctx, float *nchw, int n, int c, int h, int w,
                            const CustomPrepRoi *rois, int nroi)
{
    (void)ctx;
    (void)nchw;
    (void)n;
    (void)c;
    (void)h;
    (void)w;
    (void)rois;
    (void)nroi;
#if FAIL_MODE == 4
    return 1;
#else
    return 0;
#endif
}
#endif
