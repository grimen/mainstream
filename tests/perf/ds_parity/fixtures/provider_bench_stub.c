/* SPDX-License-Identifier: Apache-2.0 */
/* Contract observer for benchmark warm-up admission, without a GPU. */
#include "provider.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int marker, calls, releases, scope, opens, closes;
static int batch_mode, capacity, program_batch, input_batch, program_gets;

int hipMalloc(void **ptr, size_t bytes)
{
    *ptr = malloc(bytes);
    return *ptr ? 0 : 1;
}
int hipMemset(void *ptr, int value, size_t bytes)
{
    memset(ptr, value, bytes);
    return 0;
}
int hipFree(void *ptr)
{
    free(ptr);
    return 0;
}
int hipMemcpy(void *dst, const void *src, size_t bytes, int kind)
{
    (void)kind;
    memcpy(dst, src, bytes);
    return 0;
}
ProviderStatus provider_create(const ProviderConfig *cfg, ProviderKind kind, ProviderCtx **ctx)
{
    calls = releases = scope = opens = closes = program_gets = 0;
    batch_mode = cfg->batch_mode;
    capacity = cfg->batch_fixed;
    (void)kind;
    *ctx = (ProviderCtx *)&marker;
    return NV_PROV_OK;
}
ProviderStatus provider_program_get(ProviderCtx *ctx, const int64_t *shape, int32_t rank, int batch,
                                    ProviderProgram **program)
{
    (void)ctx;
    if (calls || !shape || rank != 4 || shape[0] != batch)
        return NV_PROV_ERR_BAD_ARG;
    program_batch = batch;
    program_gets++;
    *program = (ProviderProgram *)&marker;
    return NV_PROV_OK;
}
#ifndef OMIT_CAPTURE_SCOPE
ProviderStatus mgx_graph_capture_scope(ProviderCtx *ctx, int enabled)
{
    (void)ctx;
    if (enabled) {
        scope = 1;
        opens++;
    }
    else {
        scope = 2;
        closes++;
    }
    return NV_PROV_OK;
}
#endif
ProviderStatus provider_run(ProviderCtx *ctx, ProviderProgram *program, const ProviderTensor *input,
                            int32_t count, ProviderTensor **output, int32_t *outputs)
{
    (void)ctx;
    (void)program;
    (void)count;
    input_batch = (int)input[0].shape[0];
    calls++;
    const char *control = getenv("MAINSTREAM_MIGRAPHX_GRAPH");
    if (control && !strcmp(control, "1") && scope != (calls <= 10 ? 1 : 2))
        return NV_PROV_ERR_RUN;
    static ProviderTensor result;
    static int64_t result_shape[8];
    result = *input;
    if (program_batch == 16 && getenv("STUB_CORRUPT_SAMPLE"))
        ((float *)input->ptr)[0] += 0.5f;
    if (program_batch == 16 && getenv("STUB_NONFINITE_SAMPLE"))
        ((float *)input->ptr)[0] = NAN;
    memcpy(result_shape, input->shape, (size_t)input->shape_len * sizeof *result_shape);
    result_shape[0] = getenv("STUB_WRONG_OUTPUT_BATCH") ? 1 : program_batch;
    result.shape = result_shape;
    result.device = getenv("STUB_HOST_OUTPUT") ? 0 : 1;
    *output = &result;
    *outputs = 1;
    return NV_PROV_OK;
}
ProviderStatus provider_outputs_release(ProviderCtx *ctx, ProviderTensor *outputs)
{
    (void)ctx;
    (void)outputs;
    releases++;
    return getenv("STUB_RELEASE_FAIL") ? NV_PROV_ERR_RUN : NV_PROV_OK;
}
ProviderStatus provider_destroy(ProviderCtx *ctx)
{
    (void)ctx;
    printf("OBSERVER calls=%d releases=%d opens=%d closes=%d\n", calls, releases, opens, closes);
    printf("BENCH_CONFIG mode=%d capacity=%d program_batch=%d input_batch=%d program_gets=%d\n",
           batch_mode, capacity, program_batch, input_batch, program_gets);
    return NV_PROV_OK;
}
const char *provider_error_string(ProviderCtx *ctx)
{
    (void)ctx;
    return "fixture contract failure";
}
