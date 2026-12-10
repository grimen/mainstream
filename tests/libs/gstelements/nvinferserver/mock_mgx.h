/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * MIGraphX C-API stand-in for CPU tests (mgx_api.h MgxApi). Parse and compile
 * accept any readable file. Run hands the bound inputs to the test's graph
 * function, keyed by the model file's basename. This is the
 * libmigraphx_c boundary only: the provider, nvinferserver and the sample
 * processors above it are the shipped code.
 */
#ifndef NVINFERSERVER_MOCK_MGX_H
#define NVINFERSERVER_MOCK_MGX_H

#include "provider.h"

#include <stdint.h>

#define MOCK_MGX_MAX_OUT 4

typedef struct MockOut {
    const char *name;
    int64_t shape[4];
    int32_t shape_len;
    const void *data;
    int device;
} MockOut;

/* Return 0 and fill outs, or -1 (the bound inputs do not match the graph). */
typedef int (*MockGraph)(const char *model, const ProviderTensor *in, int32_t n_in, MockOut *outs,
                         int32_t *n_out);

void mock_mgx_install(MockGraph graph);
/* Number of program runs since install. */
unsigned mock_mgx_runs(void);

#endif
