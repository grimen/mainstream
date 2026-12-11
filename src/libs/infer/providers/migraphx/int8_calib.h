/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Portable FP32 INT8 calibration corpus for MIGraphX quantize_int8.
 * Not a TensorRT calibration cache. Not part of frozen provider.h.
 */
#ifndef NV_INT8_CALIB_H
#define NV_INT8_CALIB_H

#include "provider.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NV_INT8_CALIB_MAX_DIM 8
#define NV_INT8_CALIB_NAME 64

typedef struct NvInt8Calib {
    char name[NV_INT8_CALIB_NAME];
    int32_t ndim;
    int64_t shape[NV_INT8_CALIB_MAX_DIM];
    int32_t nsamples;
    size_t numel;
    float *data; /* nsamples * numel, owned */
    unsigned long long digest;
} NvInt8Calib;

/* 0 = ok. err may be NULL. Rejects missing, empty, and malformed files. */
int nv_int8_calib_load(const char *path, NvInt8Calib *out, char *err, size_t err_n);
void nv_int8_calib_free(NvInt8Calib *c);

/* Attach the corpus before provider_program_get. NULL path clears it.
 * A set corpus is fed to migraphx_quantize_int8_options_add_calibration_data
 * and changes the engine cache key. */
ProviderStatus provider_set_int8_calibration(ProviderCtx *ctx, const char *path);

/* Test-only counter (mainstream_test_ namespace, not ABI): samples passed
 * to add_calibration_data on the last real INT8 compile. */
int mainstream_test_int8_calibration_samples_used(void);

#ifdef __cplusplus
}
#endif

#endif
