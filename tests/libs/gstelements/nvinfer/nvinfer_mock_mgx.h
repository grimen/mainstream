/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Stand-in MgxApi for nvinfer tests, installed through the MIGraphX
 * provider's mgx_set_api() hook. It replaces only the compiled graph: parse
 * needs a readable model file, compile can be made to fail for one
 * precision, and run records the first input and returns fixed outputs.
 */
#ifndef NVINFER_MOCK_MGX_H
#define NVINFER_MOCK_MGX_H

#include "provider.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MOCK_MAX_OUT 4

typedef struct {
    const char *name;
    int64_t shape[5];
    int32_t rank;
    void *data;
    ProviderDataType type;
} MockOutput;

typedef struct NvInferMock {
    MockOutput outs[MOCK_MAX_OUT];
    int n_outs;
    /* A second model (by path) gets its own outputs and run count. */
    const char *model2;
    MockOutput outs2[MOCK_MAX_OUT];
    int n_outs2;
    int runs2;
    const char *accept_input; /* NULL: any input name binds */
    int fail_precision;       /* compile fails for this precision; -1 never */
    int fail_parse_above;     /* parse fails for a larger batch; 0 never */
    int parse_batch;          /* batch of the last successful parse */
    int compiles;
    int compiled_precision; /* precision of the last successful compile; -1 none */
    int runs;
    int64_t in_shape[8];
    int32_t in_rank;
    char in_name[64];
    int n_in;
    float *in_data;
    size_t in_count;
} NvInferMock;

extern NvInferMock g_mock;

/* Clears outputs and records and installs the stand-in. */
void mock_reset(void);
void mock_output_to(MockOutput *o, const char *name, const int64_t *shape, int32_t rank,
                    const void *data, size_t bytes, ProviderDataType type);
/* Appends an output of the first model. */
void mock_output(const char *name, const int64_t *shape, int32_t rank, const void *data,
                 size_t bytes, ProviderDataType type);

#ifdef __cplusplus
}
#endif

#endif
