/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Open host/HIP entry points for the shipped preprocess config names
 * (initLib, CustomAsyncTransformation, CustomTensorPreparation).
 * The CUDA NvBufSurface custom-lib ABI is not available here. The plugin
 * dlopens the configured .so and calls these C symbols. The library must
 * normalize the staged NCHW float tensor; symbol presence alone is not use.
 */
#ifndef MAINSTREAM_CUSTOM_PREPROCESS_H
#define MAINSTREAM_CUSTOM_PREPROCESS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CustomPrepRoi {
    int source_id;
    int frame_num;
    uint64_t pts;
    float left, top, width, height;
} CustomPrepRoi;

void *initLib(const char *config_path);
int CustomAsyncTransformation(const CustomPrepRoi *rois, int nroi, int processing_w,
                              int processing_h);
int CustomTensorPreparation(void *ctx, float *nchw, int n, int c, int h, int w,
                            const CustomPrepRoi *rois, int nroi);

static inline uint64_t nvdspreprocess_fnv64(const void *data, size_t n)
{
    const unsigned char *p = (const unsigned char *)data;
    uint64_t h = 14695981039346656037ull;
    size_t i;
    for (i = 0; i < n; i++) {
        h ^= p[i];
        h *= 1099511628211ull;
    }
    return h;
}

/* 0 on success. Missing library or a failing entry point is failure. */
int nvdspreprocess_custom_prepare(const char *lib_path, const char *config_path, float *host, int n,
                                  int c, int h, int w, const CustomPrepRoi *rois, int nroi);

void nvdspreprocess_evidence_prepared(int producer_id, const char *targets, const char *tensor_name,
                                      const char *shape, const CustomPrepRoi *roi,
                                      uint64_t slice_hash, uint64_t batch_hash);

#ifdef __cplusplus
}
#endif

#endif
